#include <lattice-test/Tests.hpp>
// Ordinary MD classes without NodeSystem, builders or package loading: the step is put
// together by hand as composition would.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <boundaries/Shape.hpp>
#include <boundariescpu/BoundaryPublisher.hpp>
#include <boundariescpu/Stages.hpp>
#include <classicmd/AtomData.hpp>
#include <classicmd/Atoms.hpp>
#include <classicmd/FillRegion.hpp>
#include <forcefieldscpu/Stages.hpp>
#include <integrators/Stages.hpp>
#include <parallelcpu/Executor.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <tasks/Team.hpp>
#include <transfercpu/Domain.hpp>

namespace {

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

/// A sphere of radius 1.5 in a box of 4, the step as the package builds it: the program runs
/// the first half of Verlet, wrap, hard walls, soft walls (and pairs, when asked) and the second
/// half over the parts of the atoms, then the step publishes.
struct World {
    explicit World(size_t parts = 1, bool withPairs = false) : atoms({.parts = parts, .capacity = 8192 / parts}) {
        std::vector<Parallel::Cpu::Stage> stages{
            {&predict, &predictCpu}, {&wrap, &wrapCpu}, {&walls, &wallsCpu}, {&wallForce, &wallForceCpu}};
        if (withPairs) stages.push_back({&pairs, &pairsCpu});
        stages.push_back({&correct, &correctCpu});
        program.setStages(stages);
        publish.setStages({&particles, &boundaries});
        step.setStages({&program, &publish});
    }

    void fill(size_t count, float margin, float speed, float spacing = 0.0f) {
        ClassicMD::fillRegion(atoms, memory, domain, count, margin, speed, spacing);
    }
    void place(glm::vec3 position, glm::vec3 velocity) {
        ClassicMD::place(atoms, memory, std::span(&position, 1), std::span(&velocity, 1));
    }

    /// Rows of every part in order, from the latest versions.
    template<class Field>
    std::vector<glm::vec3> all() {
        std::vector<glm::vec3> rows;
        for (size_t part = 0; part < atoms.parts().count(); ++part) {
            const auto lease = atoms.parts().field<Field>(part).source().latest()->read();
            const auto view = Data::Cpu::read<Field>(lease, atoms.rows(part));
            for (size_t i = 0; i < view.rows(); ++i)
                rows.push_back({view.template column<typename Field::X>()[i],
                                view.template column<typename Field::Y>()[i],
                                view.template column<typename Field::Z>()[i]});
        }
        return rows;
    }
    float kineticEnergy() {
        float energy = 0.0f;
        for (const glm::vec3 v : all<Vel>()) energy += 0.5f * glm::dot(v, v);
        return energy;
    }
    float deepest() {
        float deepest = 0.0f;
        for (const glm::vec3 p : all<Pos>()) deepest = std::min(deepest, domain.geometry().distance(p));
        return deepest;
    }

    Inline executor;
    Transfer::Cpu::Domain memory{{1}, executor};
    ClassicMD::Atoms atoms;
    Boundaries::Cpu::Domain domain{Boundaries::Shape::sphere(1.5f)};
    Boundaries::Cpu::WallLaws laws{domain};
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 0, 64};
    float dt = 0.01f;
    Integrators::VerletPredict predict{dt};
    Integrators::Cpu::VerletPredict predictCpu{predict, atoms};
    Boundaries::Wrap wrap{domain.space()};
    Boundaries::Cpu::Wrap wrapCpu{wrap, atoms};
    Boundaries::WallConstraint walls{laws};
    Boundaries::Cpu::WallConstraint wallsCpu{walls, atoms};
    Boundaries::WallForce wallForce{laws};
    Boundaries::Cpu::WallForce wallForceCpu{wallForce, atoms};
    ForceFields::Pairs pairs{domain.space()};
    ForceFields::Cpu::Pairs pairsCpu{pairs, atoms};
    Integrators::VerletCorrect correct{dt};
    Integrators::Cpu::VerletCorrect correctCpu{correct, atoms};
    Parallel::Cpu::Executor program{atoms.parts(), memory, team};
    Lattice::Pipeline publish, step;
    ParticleDynamics::ParticleSource<ClassicMD::DataId> particles{atoms, memory};
    Boundaries::Cpu::BoundaryPublisher boundaries{domain, memory.provider()};
};

/// The latest published boundaries.
Boundaries::Published publishedBoundaries(Boundaries::BoundarySourceAPI& source) {
    return Boundaries::Published::decode(Transfer::Cpu::map(source.boundaries().latest()->read()));
}

}

TEST(ClassicMD_stepRunsThroughTheProgram, Lattice::Fixture) {
    World world;
    world.place({0, 0, 0}, {1, 10, 0});
    world.dt = 0.01f;
    world.step.run();
    REQUIRE((world.all<Pos>()[0].y > 0.0f), "the step moved the atom");
    REQUIRE((world.program.program().instructions.size() == 5), "five stages over one part");
    auto& publication = world.particles.particles();
    const auto pos = world.atoms.parts().id<Pos>();
    REQUIRE((publication.fields() == std::vector{pos, world.atoms.parts().id<ClassicMD::DataId>()}),
            "positions and kinds are published");
    const auto version = publication.source(pos, 0).latest();
    REQUIRE((version && version->stamp() == world.atoms.parts().field<Pos>(0).source().latest()->stamp() &&
             Data::Cpu::read<Pos>(version->read(), 1).column<Pos::Y>()[0] > 0.0f),
            "the step is published: its last positions, without a copy");
    const auto published = publishedBoundaries(world.boundaries);
    REQUIRE((published.space.size() == world.domain.space().size() &&
             published.program.code.size() == world.domain.geometry().program().code.size()),
            "the step publishes the boundaries");
}

TEST(ClassicMD_atomsStayInsideAndKeepTheirEnergy, Lattice::Fixture) {
    World world{3};
    world.fill(500, 0.05f, 2.0f);
    REQUIRE((world.all<Pos>().size() == 500), "the region is filled");
    world.dt = 0.005f;
    const float before = world.kineticEnergy();
    for (int i = 0; i < 4000; ++i) world.step.run();
    REQUIRE((world.deepest() > -1e-3f), "no atom leaves the region");
    REQUIRE((std::abs(world.kineticEnergy() - before) < 1e-3f * before), "elastic walls keep the energy");
}

/// A smaller vessel reaches the walls on the next step; inelastic walls take energy.
TEST(ClassicMD_wallsFollowTheDomainAndTheirLaws, Lattice::Fixture) {
    World world;
    world.fill(300, 0.05f, 2.0f);
    world.dt = 0.005f;
    const auto version = world.boundaries.boundaries().latest()->stamp().version;
    world.domain.setShape(Boundaries::Shape::sphere(1.0f));
    world.step.run();
    REQUIRE((world.boundaries.boundaries().latest()->stamp().version > version),
            "a new shape is a new version for readers");
    world.laws.setRestitution(0.5f);
    const float before = world.kineticEnergy();
    for (int i = 0; i < 2000; ++i) world.step.run();
    REQUIRE((world.deepest() > -1e-3f), "atoms are pushed into the smaller vessel");
    REQUIRE((world.kineticEnergy() < 0.9f * before), "inelastic walls take energy");
}

/// A hard wall reflects the normal velocity scaled by restitution: an atom flying along x
/// meets the sphere of 1.5 at t = 1.5 and comes back at half its speed.
TEST(ClassicMD_hardWallReflectsWithRestitution, Lattice::Fixture) {
    World world;
    world.place({0, 0, 0}, {1, 0, 0});
    world.dt = 0.01f;
    world.laws.setRestitution(0.5f);
    for (int i = 0; i < 200; ++i) world.step.run();
    const auto position = world.all<Pos>()[0];
    const auto velocity = world.all<Vel>()[0];
    REQUIRE((std::abs(velocity.x + 0.5f) < 1e-3f), "the normal velocity is reflected and halved");
    REQUIRE((std::abs(position.x - 1.25f) < 0.02f), "the atom comes back from the wall");
}

/// A soft wall turns the atom inside its layer: it never touches the surface and leaves at its speed.
TEST(ClassicMD_softWallTurnsTheAtomBeforeTheSurface, Lattice::Fixture) {
    World world;
    world.place({0, 0, 0}, {1, 0, 0});
    world.dt = 0.005f;
    REQUIRE((world.laws.setLaw("soft").has_value()));
    world.laws.setRange(0.3f);
    world.laws.setStiffness(200.0f);
    // Out at t = 1.2, in the layer, back at x = 0 well before t = 3.
    float closest = 1.0f;
    for (int i = 0; i < 500; ++i) {
        world.step.run();
        closest = std::min(closest, world.domain.geometry().distance(world.all<Pos>()[0]));
    }
    REQUIRE((closest > 0.0f && closest < 0.3f), "turned inside the layer, never at the surface");
    REQUIRE((std::abs(world.all<Vel>()[0].x + 1.0f) < 1e-2f), "a soft wall keeps the speed");
}

/// Lennard-Jones with the defaults of the package (σ 0.2, ε 1, dt 0.002): kinetic plus pair
/// energy stays where it was, and atoms placed apart never meet closer than their size allows.
TEST(ClassicMD_pairForcesKeepTheTotalEnergy, Lattice::Fixture) {
    World world{2, true};
    world.fill(300, 0.05f, 1.0f, world.pairs.potential.sigma);
    REQUIRE((world.all<Pos>().size() == 300));
    world.dt = ForceFields::Pairs::StableStep;
    const auto total = [&] {
        std::vector<float> x, y, z;
        for (const glm::vec3 p : world.all<Pos>()) x.push_back(p.x), y.push_back(p.y), z.push_back(p.z);
        std::vector<float> fx(x.size()), fy(fx), fz(fx);
        const double potential = ForceFields::Cpu::addPairForces(world.pairs.potential, world.domain.space(), {x, y, z},
                                                                 {fx, fy, fz}, 0, x.size());
        return world.kineticEnergy() + float(potential);
    };
    const float before = total();
    for (int i = 0; i < 2000; ++i) world.step.run();
    // dt 0.005 drifts by half in these 2000 steps, 0.01 blows the atoms apart.
    REQUIRE((std::abs(total() - before) < 0.03f * std::abs(before)), "the total energy is kept");
}

TEST(ClassicMD_atomDataHasNamedRows, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain memory{{1}, executor};
    ClassicMD::AtomData data{memory};
    const size_t h = data.addRow("H");
    data.set<ClassicMD::Mass>(h, 1.008f);
    REQUIRE((data.requireRow("H") == h && data.at<ClassicMD::Mass>(h) == 1.008f && data.columns() == 5), "atom data");
    data.table().close();
}

/// Rows of a part split over threads give the same atoms, bit for bit. 4096 rows a part: the
/// pieces of four threads are whole blocks of the walls (256 rows), whose arithmetic depends on
/// where a block begins (see the plan).
TEST(ClassicMD_stepOnThreadsMatchesOneThread, Lattice::Fixture) {
    auto run = [](uint32_t workers) {
        World world{2};
        world.team.workers = workers;
        world.fill(8192, 0.02f, 2.0f);
        for (int i = 0; i < 20; ++i) world.step.run();
        auto state = world.all<Pos>();
        const auto vel = world.all<Vel>();
        state.insert(state.end(), vel.begin(), vel.end());
        return state;
    };
    const auto one = run(1);
    REQUIRE((one == run(4)), "the same atoms on one and on four threads");
}

// Setters refuse what the domain and the walls cannot take, and keep the old value.
TEST(ClassicMD_settersRefuseBadValues, Lattice::Fixture) {
    World world;
    const auto version = world.domain.version();
    const auto open = world.domain.setShapeText("tube(1)");
    REQUIRE((!open && open.error().message.find("open along y") != std::string::npos &&
             world.domain.version() == version && world.domain.shape != "tube(1)"),
            "a shape with no box is refused, the old one stays");
    const auto shape = world.domain.setShapeText("sphere(");
    REQUIRE((!shape && shape.error().begin > 0 && world.domain.version() == version), "a bad shape says where");
    REQUIRE((world.domain.setShapeText("sphere(1)") && world.domain.version() > version), "a good one is taken");
    REQUIRE((!world.laws.setLaw("sticky") && world.laws.law == "hard"), "an unknown law is refused");
}
