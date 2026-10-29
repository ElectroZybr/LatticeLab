#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <Lattice/kernel/PipelineAPI.hpp>
#include <boundaries/Shape.hpp>
#include <classicmd/AtomStorage.hpp>
#include <classicmd/BoundaryConditions.hpp>
#include <classicmd/ClassicMD.hpp>
#include <classicmd/Domain.hpp>
#include <classicmd/WallForces.hpp>
#include <classicmd/WallLaws.hpp>
#include <integrators/KDK.hpp>
#include <integrators/Verlet.hpp>
#include <lbm-runner/Metrics/MemoryTraffic.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>

// One integrator step of N atoms in a sphere: predict, wrap, hard walls, soft walls,
// correct — five jobs on the threads of a pool. Workers sleep between jobs, or first poll
// for the next one (spin); the step's jobs follow each other closely.
namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;
struct Atoms { size_t n; };

/// A pool of its own per variant. Several polling pools in one process compete for the
/// cores while the runner alternates the variants: compare polling variants one at a time
/// (the application has one polling pool per CPU device).
template<int>
Tasks::Pool& spinningPool() {
    static Tasks::Pool pool{Tasks::benchPool().threads(), std::chrono::microseconds{50}};
    return pool;
}

template<class Integrator>
struct World : Lattice::Fixture {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    World(const Input& input, Tasks::Pool& pool) : team(pool) {
        ClassicMD::fillRegion(atoms, domain, input.n, 0.02f, 1.0f);
        boundaries.setStages({&wrap, &hardWalls});
        forces.setStages({&softWalls});
        step.setStages({&boundaries, &forces});
    }
    void run(Run& run) {
        team.workers = uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        integrator.step();
    }
    ClassicMD::AtomStorage atoms;
    ClassicMD::Domain domain{Boundaries::Space(glm::vec3(-2.0f), glm::vec3(4.0f)), Boundaries::Shape::sphere(1.5f)};
    ClassicMD::WallLaws laws{domain};
    Tasks::Team team;
    ClassicMD::PeriodicWrap wrap{atoms, domain, team};
    ClassicMD::HardWalls hardWalls{atoms, laws, team};
    ClassicMD::SoftWalls softWalls{atoms, laws, team};
    Lattice::Pipeline boundaries, forces, step;
    Integrator integrator{atoms, step, team};
};

struct Sleeping : World<Integrators::Verlet> {
    explicit Sleeping(const Input& input) : World(input, Tasks::benchPool()) {}
};
struct Spinning : World<Integrators::Verlet> {
    explicit Spinning(const Input& input) : World(input, spinningPool<0>()) {}
};
struct SpinningKdk : World<Integrators::KDK> {
    explicit SpinningKdk(const Input& input) : World(input, spinningPool<1>()) {}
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
BENCH_IMPLEMENTATION(Step, Verlet, "cpu", Sleeping) {
    impl.axis<Tasks::Workers>();
    impl.measure([](Sleeping& world, Run& run) { world.run(run); });
}
BENCH_IMPLEMENTATION(Step, Verlet, "spin", Spinning) {
    impl.axis<Tasks::Workers>();
    impl.measure([](Spinning& world, Run& run) { world.run(run); });
}
// KDK keeps no previous forces: three columns fewer to read and write.
BENCH_IMPLEMENTATION(Step, Verlet, "kdk-spin", SpinningKdk) {
    impl.axis<Tasks::Workers>();
    impl.measure([](SpinningKdk& world, Run& run) { world.run(run); });
}

namespace {
/// What a step publishes for readers: x, y, z and the kind of every atom as one block in a
/// new host allocation (ClassicMD::publish).
struct Published : Lattice::Fixture {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    static constexpr std::array<std::string_view, 4> Columns{Pos::X::name, Pos::Y::name, Pos::Z::name,
                                                             ClassicMD::DataId::name};
    explicit Published(const Input& input) : block(atoms, Columns) {
        ClassicMD::fillRegion(atoms, domain, input.n, 0.02f, 1.0f);
    }
    ClassicMD::AtomStorage atoms;
    ClassicMD::Domain domain{Boundaries::Space(glm::vec3(-2.0f), glm::vec3(4.0f)), Boundaries::Shape::sphere(1.5f)};
    Data::ColumnsBlock block;
    Transfer::Cpu::Provider host{{1}};
    Transfer::Source source{{7, 1}};
};
}
BENCH_WORK(Step, Publish, Atoms, "publish x, y, z and kind of N atoms after a step") {
    work.input([](size_t n) { return Atoms{n}; });
}
BENCH_IMPLEMENTATION(Step, Publish, "cpu", Published) {
    impl.measure([](Published& data, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        return ParticleDynamics::publish(data.source, data.host, data.block).stamp().version.revision;
    });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
