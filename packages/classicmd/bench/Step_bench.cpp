#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <Lattice/kernel/PipelineAPI.hpp>
#include <boundaries/Shape.hpp>
#include <boundariescpu/Stages.hpp>
#include <classicmd/Atoms.hpp>
#include <classicmd/FillRegion.hpp>
#include <integrators/Stages.hpp>
#include <lbm-runner/Metrics/MemoryTraffic.hpp>
#include <parallelcpu/Executor.hpp>
#include <particledynamics/ParticlePublisher.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>
#include <transfercpu/Domain.hpp>

// One integrator step of N atoms in a sphere: predict, wrap, hard walls, soft walls, correct —
// by the program over fields of parts. The former pipeline over one table (cpu, kdk) is run
// r0019 of lbm.
namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;
struct Atoms { size_t n; };

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

const Boundaries::Space space{glm::vec3(-2.0f), glm::vec3(4.0f)};

/// Atoms of a region in `parts` parts, their fields in `memory`.
struct Region {
    Region(size_t n, size_t parts) : atoms({.parts = parts, .capacity = (n + parts - 1) / parts}) {
        ClassicMD::fillRegion(atoms, memory, domain, n, 0.02f, 1.0f);
    }
    Inline executor;
    Transfer::Cpu::Domain memory{{1}, executor};
    ClassicMD::Atoms atoms;
    Boundaries::Cpu::Domain domain{space, Boundaries::Shape::sphere(1.5f)};
};

/// The step by the program: the stages over the fields of `Parts` parts.
template<size_t Parts>
struct Program : Lattice::Fixture, Region {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    explicit Program(const Input& input) : Region(input.n, Parts), team(Tasks::benchPool()) {
        program.setStages({{&predict, &predictCpu},
                           {&wrap, &wrapCpu},
                           {&walls, &wallsCpu},
                           {&wallForce, &wallForceCpu},
                           {&correct, &correctCpu}});
    }
    void run(Run& run) {
        team.workers = uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        program.run();
    }
    Boundaries::Cpu::WallLaws laws{domain};
    Tasks::Team team;
    Integrators::Timestep timestep;
    Integrators::VerletPredict predict{timestep};
    Integrators::Cpu::VerletPredict predictCpu{predict, atoms};
    Boundaries::Wrap wrap{domain.space()};
    Boundaries::Cpu::Wrap wrapCpu{wrap, atoms};
    Boundaries::WallConstraint walls{laws};
    Boundaries::Cpu::WallConstraint wallsCpu{walls, atoms};
    Boundaries::WallForce wallForce{laws};
    Boundaries::Cpu::WallForce wallForceCpu{wallForce, atoms};
    Integrators::VerletCorrect correct{timestep};
    Integrators::Cpu::VerletCorrect correctCpu{correct, atoms};
    Parallel::Cpu::Executor program{atoms.parts(), memory, team};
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
// The program over fields: one part, and four, as the package splits them.
BENCH_IMPLEMENTATION(Step, Verlet, "program", Program<1>) {
    impl.axis<Tasks::Workers>();
    impl.measure([](Program<1>& world, Run& run) { world.run(run); });
}
BENCH_IMPLEMENTATION(Step, Verlet, "program4", Program<4>) {
    impl.axis<Tasks::Workers>();
    impl.measure([](Program<4>& world, Run& run) { world.run(run); });
}
namespace {
/// What a step publishes for readers: x, y, z and the kind of every atom (ParticlePublisher).
struct Published : Lattice::Fixture, Region {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    explicit Published(const Input& input) : Region(input.n, 1), team(Tasks::benchPool()) {}
    Tasks::Team team;
    ParticleDynamics::ParticlePublisher<ClassicMD::DataId> publisher{atoms, memory.provider(), nullptr, &team};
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
