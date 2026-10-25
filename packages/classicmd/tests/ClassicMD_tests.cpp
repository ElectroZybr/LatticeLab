// Ordinary MD classes without NodeSystem, builders or package loading: the step pipeline
// is put together by hand as composition would.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <boundaries/Shape.hpp>
#include <classicmd/AtomData.hpp>
#include <classicmd/AtomStorage.hpp>
#include <classicmd/BoundaryConditions.hpp>
#include <classicmd/WallForces.hpp>
#include <classicmd/WallLaws.hpp>
#include <classicmd/Domain.hpp>
#include <classicmd/ClassicMD.hpp>
#include <integrators/Verlet.hpp>
#include <tasks/Queue.hpp>

namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

using Verlet = Integrators::Verlet;

/// A sphere of radius 1.5 in a box of 4: Verlet runs boundary → forces between its halves.
struct World {
    explicit World(std::chrono::milliseconds period = std::chrono::milliseconds(16))
        : simulation(atoms, commands, domain, period) {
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
    ClassicMD::PeriodicWrap wrap{atoms, domain};
    ClassicMD::HardWalls hardWalls{atoms, laws};
    ClassicMD::SoftWalls softWalls{atoms, laws};
    Lattice::Pipeline boundaries, forces, step;
    Verlet verlet{atoms, step};
    Tasks::Queue commands;
    ClassicMD::ClassicMD simulation;
};

void simulationWithoutAnIntegratorWaits() {
    ClassicMD::AtomStorage atoms;
    atoms.add({0, 0, 0}, {1, 0, 0});
    Tasks::Queue commands;
    ClassicMD::ClassicMD simulation{atoms, commands};
    simulation.step();
    check(simulation.steps() == 0 && atoms.get<Pos>(0).x == 0.0f, "no integrator, no step");
}

void simulationStepsThroughThePipeline() {
    World world;
    world.atoms.add({0, 0, 0}, {1, 10, 0});
    world.verlet.dt = 0.01f;
    check(world.atoms.has("Energy") && world.atoms.has("PrevForceX"), "atoms and columns");
    world.simulation.step();
    check(world.atoms.get<Pos>(0).y > 0.0f, "the step moved the atom");
    check(world.simulation.boundaries().space == &world.domain.space() &&
          world.simulation.boundaries().program == &world.domain.geometry().program(), "the simulation shows its boundaries");
}

void atomsStayInsideAndKeepTheirEnergy() {
    World world;
    ClassicMD::fillRegion(world.atoms, world.domain, 500, 0.05f, 2.0f);
    check(world.atoms.mobileCount() == 500, "the region is filled");
    world.verlet.dt = 0.005f;
    const float before = world.kineticEnergy();
    for (int i = 0; i < 4000; ++i)
        world.simulation.step();
    float deepest = 0.0f;
    for (size_t i = 0; i < world.atoms.size(); ++i)
        deepest = std::min(deepest, world.domain.geometry().distance(world.atoms.get<Pos>(i)));
    check(deepest > -1e-3f, "no atom leaves the region");
    check(std::abs(world.kineticEnergy() - before) < 1e-3f * before, "elastic walls keep the energy");
}

/// A smaller vessel reaches the walls on the next step; inelastic walls take energy.
void wallsFollowTheDomainAndTheirLaws() {
    World world;
    ClassicMD::fillRegion(world.atoms, world.domain, 300, 0.05f, 2.0f);
    world.verlet.dt = 0.005f;
    const auto version = world.simulation.boundaries().version;
    world.domain.setShape(Boundaries::Shape::sphere(1.0f));
    check(world.simulation.boundaries().version > version, "a new shape is a new version for readers");
    world.laws.setRestitution(0.5f);
    const float before = world.kineticEnergy();
    for (int i = 0; i < 2000; ++i)
        world.simulation.step();
    float deepest = 0.0f;
    for (size_t i = 0; i < world.atoms.size(); ++i)
        deepest = std::min(deepest, world.domain.geometry().distance(world.atoms.get<Pos>(i)));
    check(deepest > -1e-3f, "atoms are pushed into the smaller vessel");
    check(world.kineticEnergy() < 0.9f * before, "inelastic walls take energy");
}

/// A hard wall reflects the normal velocity scaled by restitution: an atom flying along x
/// meets the sphere of 1.5 at t = 1.5 and comes back at half its speed.
void hardWallReflectsWithRestitution() {
    World world;
    world.atoms.add({0, 0, 0}, {1, 0, 0});
    world.atoms.at<InvMass>(0) = 1.0f;
    world.verlet.dt = 0.01f;
    world.laws.setRestitution(0.5f);
    for (int i = 0; i < 200; ++i)
        world.simulation.step();
    const auto position = world.atoms.get<Pos>(0);
    const auto velocity = world.atoms.get<Vel>(0);
    check(std::abs(velocity.x + 0.5f) < 1e-3f, "the normal velocity is reflected and halved");
    check(std::abs(position.x - 1.25f) < 0.02f, "the atom comes back from the wall");
}

void commandsRunOnTheSimulationThread() {
    World world{std::chrono::hours(1)};
    auto& simulation = world.simulation;
    simulation.commands().post([&] { world.verlet.dt = 0.5f; });
    check(world.verlet.dt == 0.5f, "without a running loop a command runs at once");

    std::thread worker([&] { simulation.run(); });
    // The loop's first step comes right away, the next one in an hour.
    while (simulation.steps() == 0)
        std::this_thread::yield();
    const auto thread = simulation.commands().call([] { return std::this_thread::get_id(); });
    check(thread == worker.get_id(), "commands run on the simulation thread");
    const auto before = simulation.commands().call([&] { return simulation.steps(); });
    simulation.commands().call([&] { simulation.step(); return 0; });
    check(simulation.commands().call([&] { return simulation.steps(); }) == before + 1,
          "an extra step runs between the loop's steps");
    simulation.requestStop();
    worker.join();
}

void loopStopsPromptly() {
    World world{std::chrono::hours(1)};
    auto& simulation = world.simulation;
    std::thread worker([&] { simulation.run(); });
    while (simulation.steps() == 0)
        std::this_thread::yield();
    const auto started = std::chrono::steady_clock::now();
    simulation.requestStop();
    worker.join();
    check(std::chrono::steady_clock::now() - started < std::chrono::seconds(1), "stop wakes the loop");
    check(simulation.steps() == 1, "one step per period");
}

void atomDataHasNamedRows() {
    ClassicMD::AtomData data;
    const size_t h = data.addRow("H");
    data.at<ClassicMD::Mass>(h) = 1.008f;
    check(data.requireRow("H") == h && data.columns() == 3, "atom data");
}
}

int main() {
    simulationWithoutAnIntegratorWaits();
    simulationStepsThroughThePipeline();
    atomsStayInsideAndKeepTheirEnergy();
    hardWallReflectsWithRestitution();
    wallsFollowTheDomainAndTheirLaws();
    commandsRunOnTheSimulationThread();
    loopStopsPromptly();
    atomDataHasNamedRows();
    std::cout << "ClassicMD: pipeline, walls, commands, loop and atom data passed\n";
}
