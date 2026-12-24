// Pair forces over Compute::Runtime: `xmake run ForceFields.bench [name]`.
// Compares multithreaded CPU (`pairsScalar`) and WebGPU (`Pairs.wgsl`) on the same periodic liquid.
#include <cmath>
#include <memory>
#include <random>
#include <string_view>

#include <boundaries/SpaceBox.hpp>
#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <compute/Runtime.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <data/Uniform.hpp>
#include <forcefields-cpu/Register.hpp>
#include <forcefields-wgpu/Register.hpp>
#include <forcefields/Pairs.hpp>
#include <geometry/Space.hpp>
#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>

namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;
struct Particles { size_t n; };

template<const char* DeviceId, const char* Variant>
struct PairsFixture : Lattice::Fixture {
    using Input = Particles;
    static constexpr bool Reuse = true;
    explicit PairsFixture(const Input& input)
        : events(std::make_shared<Machine::Events>()), cpu({}, Transfer::DomainId{1}, events, true),
          team(Tasks::benchPool()), atoms({.parts = 1, .capacity = input.n}), elements({.parts = 1, .capacity = 4}),
          spaceBox(Boundaries::SpaceBox::from(
              Geometry::Space(glm::vec3(0.0f), glm::vec3(std::cbrt(float(input.n)) * 2.0f), glm::bvec3(true)))),
          forceField() {
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        ForceFields::Cpu::registerKernels(rt);
        if (std::string_view(DeviceId) == "gpu0") {
            gpuInstance = std::make_shared<Wgpu::Instance>();
            gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
            Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
            ForceFields::Wgpu::registerKernels(rt);
        }

        atoms.add<Pos>({.buffers = 2});
        atoms.add<DataId>({.buffers = 2});
        atoms.add<Force>({.buffers = 2});
        elements.add<ElementLj>({.buffers = 2});

        // Liquid: 1 particle per σ³ (σ = 2.0, cutoff = 2.5σ = 5.0).
        const float boxSide = std::cbrt(float(input.n)) * 2.0f;
        std::mt19937 rng(1);
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);
        atoms.setRows(0, input.n);
        {
            auto wp = atoms.field<Pos>(0).write(cpu.memory());
            auto vp = Data::Cpu::write<Pos>(*wp, input.n);
            for (size_t i = 0; i < input.n; ++i) {
                vp.column<Pos::X>()[i] = unit(rng) * boxSide;
                vp.column<Pos::Y>()[i] = unit(rng) * boxSide;
                vp.column<Pos::Z>()[i] = unit(rng) * boxSide;
            }
            atoms.field<Pos>(0).publish(std::move(*wp));
        }
        {
            auto wi = atoms.field<DataId>(0).write(cpu.memory());
            auto vi = Data::Cpu::write<DataId>(*wi, input.n);
            for (size_t i = 0; i < input.n; ++i) vi.column()[i] = 0u;
            atoms.field<DataId>(0).publish(std::move(*wi));
        }
        {
            auto wf = atoms.field<Force>(0).write(cpu.memory());
            auto vf = Data::Cpu::write<Force>(*wf, input.n);
            std::ranges::fill(vf.column<Force::X>(), 0.0f);
            std::ranges::fill(vf.column<Force::Y>(), 0.0f);
            std::ranges::fill(vf.column<Force::Z>(), 0.0f);
            atoms.field<Force>(0).publish(std::move(*wf));
        }
        elements.setRows(0, 1);
        {
            auto we = elements.field<ElementLj>(0).write(cpu.memory());
            auto ve = Data::Cpu::write<ElementLj>(*we, 1);
            ve.column<ElementLj::Sigma>()[0] = 2.0f;
            ve.column<ElementLj::Epsilon>()[0] = 1.0f;
            elements.field<ElementLj>(0).publish(std::move(*we));
        }

        auto fn = forceField.function();
        fn.bind(atoms).bind(elements).bind(spaceBox);
        Compute::CompileOptions opts{.defaultDevice = DeviceId, .defaultVariant = Variant};
        compiled = rt.compile("bench.lj", std::move(fn), opts);
        // Warmup so mix_lj runs once and GPU buffers/clocks are resident.
        compiled();
        compiled();
    }

    ~PairsFixture() override {
        compiled.close();
        spaceBox.buffer().close();
        elements.close();
        atoms.close();
        if (gpu) rt.removeDevice("gpu0");
    }

    void run(Run& run) {
        if (!gpu)
            static_cast<Compute::CpuExecutor&>(rt.device("cpu0")).team().workers =
                uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        compiled();
    }

    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    Tasks::Team team;
    std::shared_ptr<Wgpu::Instance> gpuInstance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    Compute::Runtime rt;
    Data::Table atoms;
    Data::Table elements;
    Data::Uniform<Boundaries::SpaceBox> spaceBox;
    ForceFields::LennardJonesForce forceField;
    Compute::Compiled compiled;
};

constexpr char kCpu0[] = "cpu0";
constexpr char kGpu0[] = "gpu0";
constexpr char kScalar[] = "scalar";
constexpr char kWgpu[] = "wgpu";

using CpuPairs = PairsFixture<kCpu0, kScalar>;
using WgpuPairs = PairsFixture<kGpu0, kWgpu>;
} // namespace

BENCH_GROUP(ForceFields) { bench.config.sizes = {1'000, 4'000, 16'000}; }

BENCH_WORK(ForceFields, LennardJones, Particles, "Lennard-Jones forces of N particles, periodic box (Compute)") {
    work.input([](size_t n) { return Particles{n}; });
}
BENCH_IMPLEMENTATION(ForceFields, LennardJones, "cpu scalar", CpuPairs) {
    impl.axis<Tasks::Workers>();
    impl.measure([](CpuPairs& step, Run& run) { step.run(run); });
}
BENCH_IMPLEMENTATION(ForceFields, LennardJones, "wgpu", WgpuPairs) {
    impl.measure([](WgpuPairs& step, Run& run) { step.run(run); });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
