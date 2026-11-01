#include <lattice-test/Tests.hpp>
#include <map>
// Ordinary MD classes without NodeSystem, builders or package loading: the step pipeline
// is put together by hand as composition would.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <boundaries/Shape.hpp>
#include <classicmd/AtomData.hpp>
#include <classicmd/AtomStorage.hpp>
#include <classicmd/BoundaryConditions.hpp>
#include <boundariescpu/PeriodicWrap.hpp>
#include <forcefieldscpu/PairForces.hpp>
#include <classicmd/WallForces.hpp>
#include <classicmd/WallLaws.hpp>
#include <classicmd/Domain.hpp>
#include <classicmd/ClassicMD.hpp>
#include <integrators/Verlet.hpp>
#include <tasks/Team.hpp>
#include <tasks/Queue.hpp>
#include <transfercpu/Storage.hpp>

namespace {

using Verlet = Integrators::Verlet;

/// A sphere of radius 1.5 in a box of 4: Verlet runs boundary → forces between its halves.
struct World {
    explicit World(std::chrono::milliseconds period = std::chrono::milliseconds(16))
        : simulation(atoms, commands, host, &domain, nullptr, nullptr, period) {
        boundaries.setStages({&wrap, &hardWalls});
        forces.setStages({&softWalls});
        step.setStages({&boundaries, &forces});
        simulation.setIntegrator(&verlet);
    }

    float kineticEnergy() const {
        float energy = 0.0f;
        for (size_t i = 0; i < atoms.mobileCount(); ++i) {
            const glm::vec3 v = atoms.get<Vel>(i);
            energy += 0.5f * glm::dot(v, v);
        }
        return energy;
    }

    ClassicMD::AtomStorage atoms;
    ClassicMD::Domain domain{Boundaries::Space(glm::vec3(-2.0f), glm::vec3(4.0f)), Boundaries::Shape::sphere(1.5f)};
    ClassicMD::WallLaws laws{domain};
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 0, 64};
    Boundaries::Cpu::PeriodicWrap wrap{atoms, domain.space(), team};
    ClassicMD::HardWalls hardWalls{atoms, laws, team};
    ClassicMD::SoftWalls softWalls{atoms, laws, team};
    Lattice::Pipeline boundaries, forces, step;
    Verlet verlet{atoms, step, team};
    Tasks::Queue commands;
    Transfer::Cpu::Provider host{{1}};
    ClassicMD::ClassicMD simulation;
};

/// The latest published boundaries of a simulation.
Boundaries::Published publishedBoundaries(ClassicMD::ClassicMD& simulation) {
    return Boundaries::Published::decode(Transfer::Cpu::map(simulation.boundaries().latest()->read()));
}

TEST(ClassicMD_simulationWithoutAnIntegratorWaits, Lattice::Fixture) {
    ClassicMD::AtomStorage atoms;
    atoms.add({0, 0, 0}, {1, 0, 0});
    Tasks::Queue commands;
    Transfer::Cpu::Provider host{{1}};
    ClassicMD::ClassicMD simulation{atoms, commands, host};
    simulation.step();
    REQUIRE((simulation.steps() == 0 && atoms.get<Pos>(0).x == 0.0f), "no integrator, no step");
}

TEST(ClassicMD_simulationStepsThroughThePipeline, Lattice::Fixture) {
    World world;
    world.atoms.add({0, 0, 0}, {1, 10, 0});
    world.verlet.dt = 0.01f;
    REQUIRE((world.atoms.has("Energy") && world.atoms.has("PrevForceX")), "atoms and columns");
    world.simulation.step();
    REQUIRE((world.atoms.get<Pos>(0).y > 0.0f), "the step moved the atom");
    const auto& columns = world.simulation.particleColumns();
    REQUIRE((columns.indices().size() == 4 && columns.entries()[1].name == "y"), "x, y, z, DataId");
    const auto lease = world.simulation.particles().latest()->read();
    const auto block = Transfer::Cpu::map(lease);
    float publishedY = 0.0f;
    std::memcpy(&publishedY, block.data() + columns.offset(1, lease.storage().layout()), sizeof(publishedY));
    REQUIRE((block[0] == std::byte{1} && publishedY > 0.0f), "the step is published: one row, y moved");
    const auto published = publishedBoundaries(world.simulation);
    REQUIRE((published.space.size() == world.domain.space().size() &&
             published.program.code.size() == world.domain.geometry().program().code.size()),
            "the simulation publishes its boundaries");
}

TEST(ClassicMD_atomsStayInsideAndKeepTheirEnergy, Lattice::Fixture) {
    World world;
    ClassicMD::fillRegion(world.atoms, world.domain, 500, 0.05f, 2.0f);
    REQUIRE((world.atoms.mobileCount() == 500), "the region is filled");
    world.verlet.dt = 0.005f;
    const float before = world.kineticEnergy();
    for (int i = 0; i < 4000; ++i) world.simulation.step();
    float deepest = 0.0f;
    for (size_t i = 0; i < world.atoms.size(); ++i)
        deepest = std::min(deepest, world.domain.geometry().distance(world.atoms.get<Pos>(i)));
    REQUIRE((deepest > -1e-3f), "no atom leaves the region");
    REQUIRE((std::abs(world.kineticEnergy() - before) < 1e-3f * before), "elastic walls keep the energy");
}

/// A smaller vessel reaches the walls on the next step; inelastic walls take energy.
TEST(ClassicMD_wallsFollowTheDomainAndTheirLaws, Lattice::Fixture) {
    World world;
    ClassicMD::fillRegion(world.atoms, world.domain, 300, 0.05f, 2.0f);
    world.verlet.dt = 0.005f;
    const auto version = world.simulation.boundaries().latest()->stamp().version;
    world.domain.setShape(Boundaries::Shape::sphere(1.0f));
    world.simulation.step();
    REQUIRE((world.simulation.boundaries().latest()->stamp().version > version),
            "a new shape is a new version for readers");
    world.laws.restitution = 0.5f;
    world.laws.changed();
    const float before = world.kineticEnergy();
    for (int i = 0; i < 2000; ++i) world.simulation.step();
    float deepest = 0.0f;
    for (size_t i = 0; i < world.atoms.size(); ++i)
        deepest = std::min(deepest, world.domain.geometry().distance(world.atoms.get<Pos>(i)));
    REQUIRE((deepest > -1e-3f), "atoms are pushed into the smaller vessel");
    REQUIRE((world.kineticEnergy() < 0.9f * before), "inelastic walls take energy");
}

/// A hard wall reflects the normal velocity scaled by restitution: an atom flying along x
/// meets the sphere of 1.5 at t = 1.5 and comes back at half its speed.
TEST(ClassicMD_hardWallReflectsWithRestitution, Lattice::Fixture) {
    World world;
    world.atoms.add({0, 0, 0}, {1, 0, 0});
    world.atoms.at<InvMass>(0) = 1.0f;
    world.verlet.dt = 0.01f;
    world.laws.restitution = 0.5f;
    world.laws.changed();
    for (int i = 0; i < 200; ++i) world.simulation.step();
    const auto position = world.atoms.get<Pos>(0);
    const auto velocity = world.atoms.get<Vel>(0);
    REQUIRE((std::abs(velocity.x + 0.5f) < 1e-3f), "the normal velocity is reflected and halved");
    REQUIRE((std::abs(position.x - 1.25f) < 0.02f), "the atom comes back from the wall");
}

/// A soft wall turns the atom inside its layer: it never touches the surface and leaves at its speed.
TEST(ClassicMD_softWallTurnsTheAtomBeforeTheSurface, Lattice::Fixture) {
    World world;
    world.atoms.add({0, 0, 0}, {1, 0, 0});
    world.atoms.at<InvMass>(0) = 1.0f;
    world.verlet.dt = 0.005f;
    world.laws.law = "soft";
    world.laws.range = 0.3f;
    world.laws.stiffness = 200.0f;
    world.laws.changed();
    // Out at t = 1.2, in the layer, back at x = 0 well before t = 3.
    float closest = 1.0f;
    for (int i = 0; i < 500; ++i) {
        world.simulation.step();
        closest = std::min(closest, world.domain.geometry().distance(world.atoms.get<Pos>(0)));
    }
    REQUIRE((closest > 0.0f && closest < 0.3f), "turned inside the layer, never at the surface");
    REQUIRE((std::abs(world.atoms.get<Vel>(0).x + 1.0f) < 1e-2f), "a soft wall keeps the speed");
}

/// Lennard-Jones with the defaults of the package (σ 0.2, ε 1, dt 0.002): kinetic plus pair
/// energy stays where it was, and atoms placed apart never meet closer than their size allows.
TEST(ClassicMD_pairForcesKeepTheTotalEnergy, Lattice::Fixture) {
    World world;
    ForceFields::Cpu::PairForces pairs{world.atoms, world.domain.space(), world.team};
    world.forces.setStages({&world.softWalls, &pairs});
    ClassicMD::fillRegion(world.atoms, world.domain, 300, 0.05f, 1.0f, pairs.potential.sigma);
    REQUIRE((world.atoms.mobileCount() == 300));
    world.verlet.dt = ForceFields::Cpu::PairForces::StableStep;
    const auto total = [&] {
        std::vector<float> fx(world.atoms.size()), fy(fx), fz(fx);
        const double potential = ForceFields::Cpu::addPairForces(
            pairs.potential, world.domain.space(),
            {world.atoms.span<Pos::X>(), world.atoms.span<Pos::Y>(), world.atoms.span<Pos::Z>()}, {fx, fy, fz}, 0,
            world.atoms.size());
        return world.kineticEnergy() + float(potential);
    };
    const float before = total();
    for (int i = 0; i < 2000; ++i) world.simulation.step();
    // dt 0.005 drifts by half in these 2000 steps, 0.01 blows the atoms apart.
    REQUIRE((std::abs(total() - before) < 0.03f * std::abs(before)), "the total energy is kept");
}

TEST(ClassicMD_commandsRunOnTheSimulationThread, Lattice::Fixture) {
    World world{std::chrono::hours(1)};
    auto& simulation = world.simulation;
    world.commands.post([&] { world.verlet.dt = 0.5f; });
    REQUIRE((world.verlet.dt == 0.5f), "without a running loop a command runs at once");

    std::thread worker([&] { simulation.run(); });
    // The loop's first step comes right away, the next one in an hour.
    while (simulation.steps() == 0) std::this_thread::yield();
    const auto thread = world.commands.call([] { return std::this_thread::get_id(); });
    REQUIRE((thread == worker.get_id()), "commands run on the simulation thread");
    const auto before = world.commands.call([&] { return simulation.steps(); });
    world.commands.call([&] {
        simulation.step();
        return 0;
    });
    REQUIRE((world.commands.call([&] { return simulation.steps(); }) == before + 1),
            "an extra step runs between the loop's steps");
    simulation.requestStop();
    worker.join();
}

TEST(ClassicMD_loopStopsPromptly, Lattice::Fixture) {
    World world{std::chrono::hours(1)};
    auto& simulation = world.simulation;
    std::thread worker([&] { simulation.run(); });
    while (simulation.steps() == 0) std::this_thread::yield();
    const auto started = std::chrono::steady_clock::now();
    simulation.requestStop();
    worker.join();
    REQUIRE((std::chrono::steady_clock::now() - started < std::chrono::seconds(1)), "stop wakes the loop");
    REQUIRE((simulation.steps() == 1), "one step per period");
}

TEST(ClassicMD_runStepsBackToBackWithProgress, Lattice::Fixture) {
    World world{std::chrono::hours(1)};
    auto& simulation = world.simulation;
    simulation.runSteps(3);
    REQUIRE((simulation.steps() == 3 && simulation.progress().done == 3), "without a loop the steps run at once");

    std::thread worker([&] { simulation.run(); });
    while (simulation.steps() == 3) std::this_thread::yield();
    world.commands.call([&] { simulation.runSteps(50); });
    const auto started = std::chrono::steady_clock::now();
    while (simulation.progress().phase == "run") std::this_thread::yield();
    const auto progress = simulation.progress();
    REQUIRE((std::chrono::steady_clock::now() - started < std::chrono::seconds(5)), "steps do not wait for the period");
    REQUIRE((progress.done == 50 && progress.total == 50), "progress counts the asked steps");
    simulation.requestStop();
    worker.join();
}

TEST(ClassicMD_atomDataHasNamedRows, Lattice::Fixture) {
    ClassicMD::AtomData data;
    const size_t h = data.addRow("H");
    data.at<ClassicMD::Mass>(h) = 1.008f;
    REQUIRE((data.requireRow("H") == h && data.columns() == 5), "atom data");
}

/// Rows do not interact yet: a step split over threads gives the same atoms, bit for bit.
TEST(ClassicMD_stepOnThreadsMatchesOneThread, Lattice::Fixture) {
    auto run = [](size_t workers) {
        World world;
        world.team.workers = workers;
        ClassicMD::fillRegion(world.atoms, world.domain, 5000, 0.02f, 2.0f);
        for (int i = 0; i < 20; ++i) world.simulation.step();
        std::vector<glm::vec3> state;
        for (size_t i = 0; i < world.atoms.size(); ++i) {
            state.push_back(world.atoms.get<Pos>(i));
            state.push_back(world.atoms.get<Vel>(i));
        }
        return state;
    };
    const auto one = run(1);
    REQUIRE((one == run(4)), "the same atoms on one and on four threads");
}
}

namespace {
std::map<std::string_view, std::vector<float>> particleColumns(ClassicMD::AtomStorage& atoms) {
    std::map<std::string_view, std::vector<float>> columns;
    const auto take = [&](auto tag) {
        const auto values = atoms.span<decltype(tag)>();
        columns[decltype(tag)::name] = {values.begin(), values.end()};
    };
    take(Pos::X{}), take(Pos::Y{}), take(Pos::Z{}), take(Vel::X{}), take(Vel::Y{}), take(Vel::Z{});
    take(Force::X{}), take(Force::Y{}), take(Force::Z{});
    return columns;
}
}

// An executor runs stages side by side by what they declare: a stage writes no column it did not declare.
TEST(ClassicMD_stagesWriteOnlyWhatTheyDeclare, Lattice::Fixture) {
    World world;
    ClassicMD::fillRegion(world.atoms, world.domain, 200, 0.02f, 1.0f);
    for (size_t i = 0; i < 20; ++i) world.atoms.span<Pos::X>()[i] = 1.6f; // in the wall: the hard walls act
    std::ranges::fill(world.atoms.span<Vel::X>(), 3.0f);
    ForceFields::Cpu::PairForces pairs{world.atoms, world.domain.space(), world.team};
    const std::vector<Parallel::StageAPI*> stages{&world.wrap, &world.hardWalls, &world.softWalls, &pairs};
    std::vector<Parallel::StageAccess> declared;
    for (auto* stage : stages) {
        const auto before = particleColumns(world.atoms);
        stage->run();
        const auto after = particleColumns(world.atoms);
        const auto access = stage->access();
        for (const auto& [name, values] : before)
            if (std::ranges::find(access.writes, name) == access.writes.end())
                REQUIRE((after.at(name) == values), "column '" + std::string(name) + "' is not declared as written");
        declared.push_back(access);
    }
    REQUIRE((Parallel::waves(declared) == std::vector<size_t>{0, 1, 2, 3}),
            "wrap, hard walls, soft walls, pairs in order");
}
