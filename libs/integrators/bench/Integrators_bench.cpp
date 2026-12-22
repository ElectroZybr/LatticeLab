#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <lbm-runner/Metrics/MemoryTraffic.hpp>

#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <compute/Runtime.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <integrators-cpu/Kdk.hpp>
#include <integrators-cpu/Verlet.hpp>
#include <integrators-wgpu/Kdk.hpp>
#include <integrators-wgpu/Verlet.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>

#include <memory>
#include <random>
#include <string_view>

namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;

struct Atoms { size_t n; };

void populateTable(Data::Table& atoms, Transfer::DomainAPI& host, size_t n) {
    atoms.setRows(0, n);
    std::mt19937 rng(1);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    auto fill = [&]<class Tag>(bool unit) {
        auto w = atoms.field<Tag>(0).write(host);
        auto v = Data::Cpu::write<Tag>(*w, n);
        for (size_t a = 0; a < Data::Field<Tag>::columns; ++a)
            for (size_t i = 0; i < n; ++i) v.column(a)[i] = unit ? 1.0f : dist(rng);
        atoms.field<Tag>(0).publish(std::move(*w));
    };
    fill.operator()<Pos>(false);
    fill.operator()<Vel>(false);
    fill.operator()<Force>(false);
    fill.operator()<InvMass>(true);
}

Compute::Flow verletFlow() {
    auto predict = Compute::fn<Integrators::VerletPredict>("predict");
    predict.impl("scalar", Integrators::Cpu::verletPredictScalar);
    predict.impl("avx2", Integrators::Cpu::verletPredictAvx2, Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA);
    predict.impl("wgpu", Integrators::Wgpu::verletPredict, &Integrators::Wgpu::kVerletPredictShader);
    auto correct = Compute::fn<Integrators::VerletCorrect>("correct");
    correct.impl("scalar", Integrators::Cpu::verletCorrectScalar);
    correct.impl("avx2", Integrators::Cpu::verletCorrectAvx2, Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA);
    correct.impl("wgpu", Integrators::Wgpu::verletCorrect, &Integrators::Wgpu::kVerletCorrectShader);
    Compute::Flow flow("verlet");
    flow.add(predict);
    flow.add(correct);
    return flow;
}

Compute::Flow kdkFlow() {
    auto kickDrift = Compute::fn<Integrators::KdkKickDrift>("kick_drift");
    kickDrift.impl("scalar", Integrators::Cpu::kdkKickDriftScalar);
    kickDrift.impl("avx2", Integrators::Cpu::kdkKickDriftAvx2, Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA);
    kickDrift.impl("wgpu", Integrators::Wgpu::kdkKickDrift, &Integrators::Wgpu::kKdkKickDriftShader);
    auto kick = Compute::fn<Integrators::KdkKick>("kick");
    kick.impl("scalar", Integrators::Cpu::kdkKickScalar);
    kick.impl("avx2", Integrators::Cpu::kdkKickAvx2, Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA);
    kick.impl("wgpu", Integrators::Wgpu::kdkKick, &Integrators::Wgpu::kKdkKickShader);
    Compute::Flow flow("kdk");
    flow.add(kickDrift);
    flow.add(kick);
    return flow;
}

template<bool IsKdk, const char* DeviceId, const char* Variant>
struct SchemeFixture : Lattice::Fixture {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    explicit SchemeFixture(const Input& input)
        : events(std::make_shared<Machine::Events>()), cpu({}, Transfer::DomainId{1}, events, true),
          team(Tasks::benchPool()), atoms({.parts = 1, .capacity = input.n}) {
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        if (std::string_view(DeviceId) == "gpu0") {
            gpuInstance = std::make_shared<Wgpu::Instance>();
            gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
            Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
        }
        atoms.add<Pos>({.buffers = 3});
        atoms.add<Vel>({.buffers = 2});
        atoms.add<Force>({.buffers = 2});
        atoms.add<InvMass>({.buffers = 2});
        populateTable(atoms, cpu.memory(), input.n);

        Compute::CompileOptions opts{.defaultDevice = DeviceId, .defaultVariant = Variant};
        step = rt.compile(IsKdk ? "bench.kdk" : "bench.verlet", IsKdk ? kdkFlow() : verletFlow(), opts, atoms, params);
        // Прогрев до замера (особенно важно для резидентности данных на GPU).
        step();
    }
    ~SchemeFixture() override {
        step.close();
        params.buffer().close();
        atoms.close();
        if (gpu) rt.removeDevice("gpu0");
    }
    void run(Run& run) {
        if (!gpu)
            static_cast<Compute::CpuExecutor&>(rt.device("cpu0")).team().workers =
                uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        step();
    }
    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    Tasks::Team team;
    std::shared_ptr<Wgpu::Instance> gpuInstance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    Compute::Runtime rt;
    Data::Table atoms;
    Data::Uniform<Integrators::StepParams> params{{.dt = 0.005f}};
    Compute::Compiled step;
};

constexpr char kCpu0[] = "cpu0";
constexpr char kGpu0[] = "gpu0";
constexpr char kScalar[] = "scalar";
constexpr char kAvx2[] = "avx2";
constexpr char kWgpu[] = "wgpu";

using VerletScalar = SchemeFixture<false, kCpu0, kScalar>;
using VerletAvx2 = SchemeFixture<false, kCpu0, kAvx2>;
using VerletWgpu = SchemeFixture<false, kGpu0, kWgpu>;
using KdkScalar = SchemeFixture<true, kCpu0, kScalar>;
using KdkAvx2 = SchemeFixture<true, kCpu0, kAvx2>;
using KdkWgpu = SchemeFixture<true, kGpu0, kWgpu>;

} // namespace

BENCH_GROUP(Integrators) {
    bench.config.sizes = {1'000, 100'000, 1'000'000, 4'000'000};
    bench.stages.add<Lattice::Benchmarks::MemoryTraffic>().samples(10);
}

BENCH_WORK(Integrators, Verlet, Atoms, "velocity Verlet: predict and correct of N particles") {
    work.input([](size_t n) { return Atoms{n}; });
}
BENCH_IMPLEMENTATION(Integrators, Verlet, "scalar", VerletScalar) {
    impl.axis<Tasks::Workers>();
    impl.measure([](VerletScalar& step, Run& run) { step.run(run); });
}
#if defined(__x86_64__) || defined(_M_X64)
BENCH_IMPLEMENTATION(Integrators, Verlet, "avx2", VerletAvx2) {
    impl.axis<Tasks::Workers>();
    impl.measure([](VerletAvx2& step, Run& run) { step.run(run); });
}
#endif
BENCH_IMPLEMENTATION(Integrators, Verlet, "wgpu", VerletWgpu) {
    impl.measure([](VerletWgpu& step, Run& run) { step.run(run); });
}

BENCH_WORK(Integrators, Kdk, Atoms, "KDK: kick-drift and kick of N particles") {
    work.input([](size_t n) { return Atoms{n}; });
}
BENCH_IMPLEMENTATION(Integrators, Kdk, "scalar", KdkScalar) {
    impl.axis<Tasks::Workers>();
    impl.measure([](KdkScalar& step, Run& run) { step.run(run); });
}
#if defined(__x86_64__) || defined(_M_X64)
BENCH_IMPLEMENTATION(Integrators, Kdk, "avx2", KdkAvx2) {
    impl.axis<Tasks::Workers>();
    impl.measure([](KdkAvx2& step, Run& run) { step.run(run); });
}
#endif
BENCH_IMPLEMENTATION(Integrators, Kdk, "wgpu", KdkWgpu) {
    impl.measure([](KdkWgpu& step, Run& run) { step.run(run); });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
