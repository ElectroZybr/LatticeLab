#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <lbm-runner/Metrics/MemoryTraffic.hpp>
#include <integrators/KDK.hpp>
#include <integrators/Verlet.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>
#include <random>

// The integrators alone: one step of N mobile particles around an empty rest of the step,
// on the threads of a pool that polls 50 µs for the next job (as a CPU device's does).
// MemoryTraffic gives the DRAM bytes of a step: integrators only stream columns.
namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;
using namespace ParticleDynamics;
struct Particles { size_t n; };

struct Nothing final : Lattice::PipelineAPI {
    void run() override {}
};

Tasks::Pool& pool() {
    static Tasks::Pool pool{Tasks::benchPool().threads(), std::chrono::microseconds{50}};
    return pool;
}

template<class Integrator>
struct Step : Lattice::Fixture {
    using Input = Particles;
    static constexpr bool Reuse = true;
    explicit Step(const Input& input) : team(pool()) {
        std::mt19937 random(1);
        std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
        for (size_t i = 0; i < input.n; ++i) {
            const size_t row =
                storage.add({unit(random), unit(random), unit(random)}, {unit(random), unit(random), unit(random)});
            storage.at<InvMass>(row) = 1.0f;
            storage.at<Force::X>(row) = unit(random);
        }
    }
    void run(Run& run) {
        team.workers = uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        integrator.step();
    }
    ParticleStorage storage;
    Nothing rest;
    Tasks::Team team;
    Integrator integrator{storage, rest, team};
};
using VerletStep = Step<Integrators::Verlet>;
using KdkStep = Step<Integrators::KDK>;
}
BENCH_GROUP(Integrators) {
    bench.config.sizes = {1'000, 100'000, 1'000'000, 4'000'000};
    bench.stages.add<Lattice::Benchmarks::MemoryTraffic>().samples(10);
}

BENCH_WORK(Integrators, Verlet, Particles, "velocity Verlet: predict and correct of N particles") {
    work.input([](size_t n) { return Particles{n}; });
}
BENCH_IMPLEMENTATION(Integrators, Verlet, "cpu", VerletStep) {
    impl.axis<Tasks::Workers>();
    impl.measure([](VerletStep& step, Run& run) { step.run(run); });
}

BENCH_WORK(Integrators, KDK, Particles, "kick-drift-kick: two kicks and a drift of N particles") {
    work.input([](size_t n) { return Particles{n}; });
}
BENCH_IMPLEMENTATION(Integrators, KDK, "cpu", KdkStep) {
    impl.axis<Tasks::Workers>();
    impl.measure([](KdkStep& step, Run& run) { step.run(run); });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
