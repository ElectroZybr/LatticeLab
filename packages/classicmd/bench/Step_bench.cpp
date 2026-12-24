#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <lbm-runner/Metrics/MemoryTraffic.hpp>

#include <memory>

#include <boundaries-cpu/Register.hpp>
#include <boundaries/WallLaws.hpp>
#include <classicmd/Atoms.hpp>
#include <classicmd/FillRegion.hpp>
#include <compute-cpu/Executor.hpp>
#include <geometry/Shape.hpp>
#include <integrators-cpu/Register.hpp>
#include <integrators/Schemes.hpp>
#include <machine/CpuDevice.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>

// One Verlet step of N atoms in a sphere: predict, wrap, hard walls, soft walls, correct —
// directly over `Compute::Runtime`.
namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;
struct Atoms { size_t n; };

template<size_t Parts>
struct Program : Lattice::Fixture {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    explicit Program(const Input& input)
        : events(std::make_shared<Machine::Events>()), cpu({}, Transfer::DomainId{1}, events, true),
          team(Tasks::benchPool()), atoms({.parts = Parts, .capacity = (input.n + Parts - 1) / Parts}),
          domain(Geometry::Shape::sphere(1.5f)), laws(domain), integrator(0.01f) {
        Compute::Cpu::addDevice(runtime, "cpu0", cpu, team);
        Integrators::Cpu::registerKernels(runtime);
        Boundaries::Cpu::registerKernels(runtime);
        ClassicMD::fillRegion(atoms, cpu.memory(), domain, input.n, 0.02f, 1.0f);
        auto stepFn = integrator.buildStep(laws.function());
        stepFn.bind(atoms.parts());
        compiled = runtime.compile("step", stepFn);
    }
    ~Program() {
        compiled.close();
        atoms.parts().close();
        runtime.clearDevices();
    }
    void run(Run& run) {
        team.workers = uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        compiled();
    }
    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    Tasks::Team team;
    ClassicMD::Atoms atoms;
    Boundaries::Domain domain;
    Boundaries::WallLaws laws;
    Integrators::Verlet integrator;
    Compute::Runtime runtime;
    Compute::Compiled compiled;
};
} // namespace

// DRAM bytes per step (AMD Data Fabric counters): whether a step is bound by memory.
BENCH_GROUP(Step) {
    bench.config.sizes = {1'000, 10'000, 100'000, 1'000'000};
    bench.stages.add<Lattice::Benchmarks::MemoryTraffic>().samples(10);
}

BENCH_WORK(Step, Verlet, Atoms, "one Verlet step of N atoms in a sphere with hard and soft walls") {
    work.input([](size_t n) { return Atoms{n}; });
}
BENCH_IMPLEMENTATION(Step, Verlet, "program", Program<1>) {
    impl.axis<Tasks::Workers>();
    impl.measure([](Program<1>& world, Run& run) { world.run(run); });
}
BENCH_IMPLEMENTATION(Step, Verlet, "program4", Program<4>) {
    impl.axis<Tasks::Workers>();
    impl.measure([](Program<4>& world, Run& run) { world.run(run); });
}
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
