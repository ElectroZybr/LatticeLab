#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <lbm-runner/Metrics/MemoryTraffic.hpp>
#include <integrators/KDK.hpp>
#include <integrators/Stages.hpp>
#include <transfercpu/Domain.hpp>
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
struct Atoms { size_t n; };

struct Nothing final : Lattice::PipelineAPI {
    void run() override {}
};

template<class Integrator>
struct Step : Lattice::Fixture {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    explicit Step(const Input& input) : team(Tasks::benchPool()) {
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
        integrator.run();
    }
    ParticleStorage storage;
    Nothing rest;
    Tasks::Team team;
    Integrator integrator{storage, rest, team};
};
using VerletStep = Step<Integrators::Verlet>;
using KdkStep = Step<Integrators::KDK>;

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

/// The halves of Verlet over one part of fields: new versions are written into buffers of their
/// own instead of in place; the buffers are taken once, the kernels alone are measured.
struct VerletParts : Lattice::Fixture {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    explicit VerletParts(const Input& input) : team(Tasks::benchPool()), particles({.parts = 1, .capacity = input.n}) {
        particles.setRows(0, input.n, input.n);
        auto& parts = particles.parts();
        parts.add<Pos>({.buffers = 4});
        parts.add<Vel>({.buffers = 4});
        parts.add<Force>({.buffers = 4});
        parts.add<InvMass>({.buffers = 4});
        std::mt19937 random(1);
        std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
        const auto fill = [&]<class Field>(float (*value)(std::mt19937&, std::uniform_real_distribution<float>&)) {
            auto write = parts.field<Field>(0).write(host);
            for (auto& byte : Transfer::Cpu::map(*write)) byte = std::byte{0};
            const auto view = Data::Cpu::write<Field>(*write, input.n);
            [&]<class... C>(std::tuple<C...>*) {
                (std::ranges::generate(view.template column<C>(), [&] { return value(random, unit); }), ...);
            }(static_cast<typename Data::Field<Field>::Columns*>(nullptr));
            const auto version = parts.field<Field>(0).publish(std::move(*write));
            return parts.field<Field>(0).read(version, host).read();
        };
        const auto any = [](std::mt19937& r, std::uniform_real_distribution<float>& u) { return u(r); };
        const auto one = [](std::mt19937&, std::uniform_real_distribution<float>&) { return 1.0f; };
        pos.emplace(fill.operator()<Pos>(any));
        vel.emplace(fill.operator()<Vel>(any));
        force.emplace(fill.operator()<Force>(any));
        invMass.emplace(fill.operator()<InvMass>(one));
        nextPos = parts.field<Pos>(0).write(host);
        cleared = parts.field<Force>(0).write(host);
        nextVel = parts.field<Vel>(0).write(host);
        first = Parallel::Cpu::PartIo{0, input.n};
        second = Parallel::Cpu::PartIo{0, input.n};
        first.input<Pos>(0, *pos, input.n);
        first.input<Vel>(0, *vel, input.n);
        first.input<Force>(0, *force, input.n);
        first.input<InvMass>(0, *invMass, input.n);
        first.output<Pos>(*nextPos);
        first.output<Force>(*cleared);
        second.input<Vel>(0, *vel, input.n);
        second.input<Force>(0, *force, input.n);
        second.input<Integrators::PrevForce>(0, *force, input.n);
        second.input<InvMass>(0, *invMass, input.n);
        second.output<Vel>(*nextVel);
    }
    ~VerletParts() override {
        pos.reset(), vel.reset(), force.reset(), invMass.reset();
        nextPos.reset(), cleared.reset(), nextVel.reset();
        particles.parts().close();
    }
    void run(Run& run) {
        team.workers = uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        Parallel::Cpu::run(team, predict, first);
        Parallel::Cpu::run(team, correct, second);
    }
    Tasks::Team team;
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    ParticleDynamics::Particles particles;
    Integrators::Timestep step{.dt = 0.01f};
    Integrators::VerletPredict predictModel{step};
    Integrators::VerletCorrect correctModel{step};
    Integrators::Cpu::VerletPredict predict{predictModel, particles};
    Integrators::Cpu::VerletCorrect correct{correctModel, particles};
    std::optional<Transfer::ReadLease> pos, vel, force, invMass;
    std::optional<Transfer::WriteLease> nextPos, cleared, nextVel;
    Parallel::Cpu::PartIo first{0, 0}, second{0, 0};
};
}
BENCH_GROUP(Integrators) {
    bench.config.sizes = {1'000, 100'000, 1'000'000, 4'000'000};
    bench.stages.add<Lattice::Benchmarks::MemoryTraffic>().samples(10);
}

BENCH_WORK(Integrators, Verlet, Atoms, "velocity Verlet: predict and correct of N particles") {
    work.input([](size_t n) { return Atoms{n}; });
}
BENCH_IMPLEMENTATION(Integrators, Verlet, "cpu", VerletStep) {
    impl.axis<Tasks::Workers>();
    impl.measure([](VerletStep& step, Run& run) { step.run(run); });
}

// The same halves over fields of a part: a new version per field instead of in place.
BENCH_IMPLEMENTATION(Integrators, Verlet, "parts", VerletParts) {
    impl.axis<Tasks::Workers>();
    impl.measure([](VerletParts& step, Run& run) { step.run(run); });
}

BENCH_WORK(Integrators, KDK, Atoms, "kick-drift-kick: two kicks and a drift of N particles") {
    work.input([](size_t n) { return Atoms{n}; });
}
BENCH_IMPLEMENTATION(Integrators, KDK, "cpu", KdkStep) {
    impl.axis<Tasks::Workers>();
    impl.measure([](KdkStep& step, Run& run) { step.run(run); });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
