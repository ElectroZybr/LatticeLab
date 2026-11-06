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
    float dt = 0.01f;
    Integrators::VerletPredict predict{dt};
    Integrators::Cpu::VerletPredict predictCpu{predict, atoms};
    Boundaries::Wrap wrap{domain.space()};
    Boundaries::Cpu::Wrap wrapCpu{wrap, atoms};
    Boundaries::WallConstraint walls{laws};
    Boundaries::Cpu::WallConstraint wallsCpu{walls, atoms};
    Boundaries::WallForce wallForce{laws};
    Boundaries::Cpu::WallForce wallForceCpu{wallForce, atoms};
    Integrators::VerletCorrect correct{dt};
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
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
