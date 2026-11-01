#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <Lattice/kernel/PipelineAPI.hpp>
#include <boundaries/Shape.hpp>
#include <boundariescpu/PeriodicWrap.hpp>
#include <classicmd/AtomStorage.hpp>
#include <boundariescpu/HardWalls.hpp>
#include <boundariescpu/SoftWalls.hpp>
#include <classicmd/FillRegion.hpp>
#include <integrators/KDK.hpp>
#include <integrators/Verlet.hpp>
#include <particledynamics/ParticlePublisher.hpp>
#include <lbm-runner/Metrics/MemoryTraffic.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>

// One integrator step of N atoms in a sphere: predict, wrap, hard walls, soft walls,
// correct — five jobs on the threads of a pool; the step's jobs follow each other closely.
namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;
struct Atoms { size_t n; };

template<class Integrator>
struct World : Lattice::Fixture {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    World(const Input& input, Tasks::Pool& pool) : team(pool) {
        ClassicMD::fillRegion(atoms, domain, input.n, 0.02f, 1.0f);
        boundary.setStages({&wrap, &hardWalls});
        forces.setStages({&softWalls});
        interactions.setStages({&boundary, &forces});
    }
    void run(Run& run) {
        team.workers = uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        integrator.run();
    }
    ClassicMD::AtomStorage atoms;
    Boundaries::Cpu::Domain domain{Boundaries::Space(glm::vec3(-2.0f), glm::vec3(4.0f)),
                                   Boundaries::Shape::sphere(1.5f)};
    Boundaries::Cpu::WallLaws laws{domain};
    Tasks::Team team;
    Boundaries::Cpu::PeriodicWrap wrap{atoms, domain.space(), team};
    Boundaries::Cpu::HardWalls hardWalls{atoms, laws, team};
    Boundaries::Cpu::SoftWalls softWalls{atoms, laws, team};
    Lattice::Pipeline boundary, forces, interactions;
    Integrator integrator{atoms, interactions, team};
};

struct VerletWorld : World<Integrators::Verlet> {
    explicit VerletWorld(const Input& input) : World(input, Tasks::benchPool()) {}
};
struct KdkWorld : World<Integrators::KDK> {
    explicit KdkWorld(const Input& input) : World(input, Tasks::benchPool()) {}
};
}
// DRAM bytes per step (AMD Data Fabric counters): whether a step is bound by memory.
BENCH_GROUP(Step) {
    bench.config.sizes = {1'000, 10'000, 100'000, 1'000'000};
    bench.stages.add<Lattice::Benchmarks::MemoryTraffic>().samples(10);
}

BENCH_WORK(Step, Verlet, Atoms, "one Verlet step of N atoms in a sphere with hard and soft walls") {
    work.input([](size_t n) { return Atoms{n}; });
}
BENCH_IMPLEMENTATION(Step, Verlet, "cpu", VerletWorld) {
    impl.axis<Tasks::Workers>();
    impl.measure([](VerletWorld& world, Run& run) { world.run(run); });
}
// KDK keeps no previous forces: three columns fewer to read and write.
BENCH_IMPLEMENTATION(Step, Verlet, "kdk", KdkWorld) {
    impl.axis<Tasks::Workers>();
    impl.measure([](KdkWorld& world, Run& run) { world.run(run); });
}

namespace {
/// What a step publishes for readers: x, y, z and the kind of every atom (ParticlePublisher).
struct Published : Lattice::Fixture {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    explicit Published(const Input& input) : team(Tasks::benchPool()) {
        ClassicMD::fillRegion(atoms, domain, input.n, 0.02f, 1.0f);
    }
    ClassicMD::AtomStorage atoms;
    Boundaries::Cpu::Domain domain{Boundaries::Space(glm::vec3(-2.0f), glm::vec3(4.0f)),
                                   Boundaries::Shape::sphere(1.5f)};
    Transfer::Cpu::Provider host{{1}};
    Tasks::Team team;
    ParticleDynamics::ParticlePublisher<ClassicMD::DataId> publisher{atoms, host, nullptr, &team};
};
}
BENCH_WORK(Step, Publish, Atoms, "publish x, y, z and kind of N atoms after a step") {
    work.input([](size_t n) { return Atoms{n}; });
}
BENCH_IMPLEMENTATION(Step, Publish, "table", Published) {
    impl.axis<Tasks::Workers>();
    impl.measure([](Published& data, Run& run) {
        data.team.workers = uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        data.publisher.run();
    });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
