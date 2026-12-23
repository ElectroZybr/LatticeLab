#include <lbm-runner/Benchmarks.hpp>

#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <compute/Runtime.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <data/Uniform.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>
#include <transfer/Versions.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <tuple>
#include <vector>

namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;

struct CountInput { size_t n; };

namespace RtFields {
struct Pos {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "x"; };
    struct Y { using type = float; static constexpr std::string_view name = "y"; };
    struct Z { using type = float; static constexpr std::string_view name = "z"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};
struct Vel {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "vx"; };
    struct Y { using type = float; static constexpr std::string_view name = "vy"; };
    struct Z { using type = float; static constexpr std::string_view name = "vz"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};
struct Force {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "fx"; };
    struct Y { using type = float; static constexpr std::string_view name = "fy"; };
    struct Z { using type = float; static constexpr std::string_view name = "fz"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};
struct InvMass { using type = float; };
} // namespace RtFields

struct RtStepParams { float dt = 0.005f; };
using RtPrevForce = Compute::Initial<RtFields::Force>;

struct RtPredict {
    using Signature = void(const RtFields::Pos&, Compute::Write<RtFields::Pos>, const RtFields::Vel&,
                           const RtPrevForce&, const RtFields::InvMass&, const RtStepParams&);
};
struct RtCorrect {
    using Signature = void(RtFields::Vel&, const RtFields::Force&, const RtPrevForce&, const RtFields::InvMass&,
                           const RtStepParams&);
};

namespace RtCpu {
using Pos = Data::Cpu::Field<RtFields::Pos>;
using Vel = Data::Cpu::Field<RtFields::Vel>;
using Force = Data::Cpu::Field<RtFields::Force>;
using InvMass = Data::Cpu::Field<RtFields::InvMass>;
using PrevForce = Compute::Initial<Force>;

void predict(Compute::CpuPass& pass, const Pos& prevPos, Compute::Write<Pos> pos, const Vel& vel,
             const PrevForce& prevForce, const InvMass& invMass, const RtStepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto invM = invMass.column();
    const float dt = p.dt, halfDt = 0.5f * dt;
    for (size_t a = 0; a < Pos::ColumnCount; ++a) {
        const auto x0 = prevPos.column(a), v = vel.column(a), f = prevForce.column(a);
        auto x1 = pos.column(a);
        for (size_t i = begin; i < end; ++i) x1[i] = x0[i] + (v[i] + f[i] * invM[i] * halfDt) * dt;
    }
}

void correct(Compute::CpuPass& pass, Vel& vel, const Force& force, const PrevForce& prevForce, const InvMass& invMass,
             const RtStepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto invM = invMass.column();
    const float halfDt = 0.5f * p.dt;
    for (size_t a = 0; a < Vel::ColumnCount; ++a) {
        auto v = vel.column(a);
        const auto f = force.column(a), pf = prevForce.column(a);
        for (size_t i = begin; i < end; ++i) v[i] += (pf[i] + f[i]) * (halfDt * invM[i]);
    }
}
} // namespace RtCpu

namespace RtWgpu {
using Pos = Data::Wgpu::Field<RtFields::Pos>;
using Vel = Data::Wgpu::Field<RtFields::Vel>;
using Force = Data::Wgpu::Field<RtFields::Force>;
using InvMass = Data::Wgpu::Field<RtFields::InvMass>;
using PrevForce = Compute::Initial<Force>;

inline const ::Wgpu::ShaderSpec kPredictShader{
    .moduleDir = COMPUTE_BENCH_SHADERS, .file = "VerletPredict.wgsl", .workgroupSize = 64};
inline const ::Wgpu::ShaderSpec kCorrectShader{
    .moduleDir = COMPUTE_BENCH_SHADERS, .file = "VerletCorrect.wgsl", .workgroupSize = 64};

void predict(Compute::WgpuPass& pass, const Pos& prevPos, Compute::Write<Pos> pos, const Vel& vel,
             const PrevForce& prevForce, const InvMass& invMass, const Data::Wgpu::Uniform<RtStepParams>& p) {
    struct PartInfo { uint32_t rows, capacity; };
    pass.dispatch(kPredictShader, pass.rows(), prevPos, pos, vel, prevForce, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(pos.capacity())});
}

void correct(Compute::WgpuPass& pass, Vel& vel, const Force& force, const PrevForce& prevForce, const InvMass& invMass,
             const Data::Wgpu::Uniform<RtStepParams>& p) {
    struct PartInfo { uint32_t rows, capacity; };
    pass.dispatch(kCorrectShader, pass.rows(), vel, force, prevForce, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(vel.capacity())});
}
} // namespace RtWgpu

Compute::Fn<RtPredict> makePredictFn(std::string name = "predict") {
    auto fn = Compute::fn<RtPredict>(std::move(name));
    fn.impl("cpu", RtCpu::predict);
    fn.impl("wgpu", RtWgpu::predict, &RtWgpu::kPredictShader);
    return fn;
}

Compute::Fn<RtCorrect> makeCorrectFn(std::string name = "correct") {
    auto fn = Compute::fn<RtCorrect>(std::move(name));
    fn.impl("cpu", RtCpu::correct);
    fn.impl("wgpu", RtWgpu::correct, &RtWgpu::kCorrectShader);
    return fn;
}

Compute::Flow makeVerletFlow() {
    Compute::Flow flow("verlet");
    flow.add(makePredictFn());
    flow.add(makeCorrectFn());
    return flow;
}

Compute::Flow makeChainFlow(size_t ops) {
    Compute::Flow flow("chain");
    for (size_t i = 0; i < ops; ++i) flow.add(makeCorrectFn("op" + std::to_string(i)));
    return flow;
}

void initAtomsTable(Data::Table& atoms, Transfer::DomainAPI& host, size_t rowsPerPart) {
    atoms.add<RtFields::Pos>({.buffers = 3});
    atoms.add<RtFields::Vel>({.buffers = 2});
    atoms.add<RtFields::Force>({.buffers = 2});
    atoms.add<RtFields::InvMass>({.buffers = 2});
    std::mt19937 rng(42);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    for (size_t p = 0; p < atoms.count(); ++p) {
        atoms.setRows(p, rowsPerPart);
        auto fill = [&]<class Tag>(bool unit) {
            auto w = atoms.field<Tag>(p).write(host);
            auto v = Data::Cpu::write<Tag>(*w, rowsPerPart);
            for (size_t a = 0; a < Data::Field<Tag>::columns; ++a)
                for (size_t i = 0; i < rowsPerPart; ++i) v.column(a)[i] = unit ? 1.0f : dist(rng);
            atoms.field<Tag>(p).publish(std::move(*w));
        };
        fill.operator()<RtFields::Pos>(false);
        fill.operator()<RtFields::Vel>(false);
        fill.operator()<RtFields::Force>(false);
        fill.operator()<RtFields::InvMass>(true);
    }
}

void drainGpu(Machine::GpuDevice* gpu, std::initializer_list<Data::Table*> tables) {
    if (!gpu) return;
    bool pending = true;
    while (pending) {
        pending = false;
        for (auto* t : tables)
            if (t && !t->idle()) pending = true;
        if (pending) gpu->memory().serve();
    }
}

// ============================================================================
// 1. Dispatch / StepOverhead
// ============================================================================

struct DirectCpuDispatch : Lattice::Fixture {
    using Input = CountInput;
    static constexpr bool Reuse = true;
    static constexpr size_t Rows = 64;
    explicit DirectCpuDispatch(const Input& input)
        : ops(input.n), vel(Rows * 3, 1.0f), f(Rows * 3, 0.5f), im(Rows, 1.0f) {}
    float run(Run& run) {
        auto span = run.trace().span(Phase::Execute);
        const float halfDt = 0.0025f;
        for (size_t op = 0; op < ops; ++op) {
            for (size_t a = 0; a < 3; ++a) {
                float* v = vel.data() + a * Rows;
                const float* fc = f.data() + a * Rows;
                for (size_t i = 0; i < Rows; ++i) v[i] += (fc[i] + fc[i]) * (halfDt * im[i]);
            }
        }
        return vel[0];
    }
    size_t ops;
    std::vector<float> vel, f, im;
};

template<bool UseGpu, bool DetailedTimings>
struct RuntimeDispatchFixture : Lattice::Fixture {
    using Input = CountInput;
    static constexpr bool Reuse = true;
    static constexpr size_t Rows = 64;
    explicit RuntimeDispatchFixture(const Input& input)
        : events(std::make_shared<Machine::Events>()), cpu({}, Transfer::DomainId{1}, events, true),
          team(Tasks::benchPool(), 1, 64), atoms({.parts = 1, .capacity = Rows}) {
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        if constexpr (UseGpu) {
            gpuInstance = std::make_shared<Wgpu::Instance>();
            gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
            Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
        }
        initAtomsTable(atoms, cpu.memory(), Rows);
        Compute::CompileOptions opts{.defaultDevice = UseGpu ? "gpu0" : "cpu0",
                                     .defaultVariant = UseGpu ? "wgpu" : "cpu"};
        step = rt.compile("dispatch", makeChainFlow(input.n), opts, atoms, params);
        rt.setDetailedTimings(DetailedTimings);
        step();
    }
    ~RuntimeDispatchFixture() override {
        step.close();
        params.buffer().close();
        atoms.close();
        drainGpu(gpu.get(), {&atoms});
        rt.clearDevices();
    }
    void run(Run& run) {
        auto span = run.trace().span(Phase::Execute);
        step();
    }
    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    Tasks::Team team;
    std::shared_ptr<Wgpu::Instance> gpuInstance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    Compute::Runtime rt;
    Data::Table atoms;
    Data::Uniform<RtStepParams> params{{.dt = 0.005f}};
    Compute::Compiled step;
};

using DispatchCpu = RuntimeDispatchFixture<false, false>;
using DispatchCpuTimed = RuntimeDispatchFixture<false, true>;
using DispatchWgpu = RuntimeDispatchFixture<true, false>;

// ============================================================================
// 2. MultiProgram / SharedRuntime (single-owner)
// ============================================================================

template<bool UseGpu, bool ExecThenWrite>
struct MultiProgramFixture : Lattice::Fixture {
    using Input = CountInput;
    static constexpr bool Reuse = true;
    static constexpr size_t WriteBytes = 65536;
    static constexpr int WriteIters = 32;

    explicit MultiProgramFixture(const Input& input)
        : events(std::make_shared<Machine::Events>()), cpu({}, Transfer::DomainId{1}, events, true),
          team(Tasks::benchPool()), atomsA({.parts = 1, .capacity = input.n}),
          atomsB({.parts = 1, .capacity = input.n}), payload(WriteBytes, std::byte{7}) {
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        if constexpr (UseGpu) {
            gpuInstance = std::make_shared<Wgpu::Instance>();
            gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
            Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
        }
        initAtomsTable(atomsA, cpu.memory(), input.n);
        initAtomsTable(atomsB, cpu.memory(), input.n);
        Compute::CompileOptions opts{.defaultDevice = UseGpu ? "gpu0" : "cpu0",
                                     .defaultVariant = UseGpu ? "wgpu" : "cpu"};
        stepA = rt.compile("progA", makeVerletFlow(), opts, atomsA, paramsA);
        stepA();
        if constexpr (!ExecThenWrite) {
            stepB = rt.compile("progB", makeVerletFlow(), opts, atomsB, paramsB);
            stepB();
        } else {
            writeVersions = std::make_unique<Transfer::Versions>(
                Transfer::uniqueDataset(), Transfer::Layout{.bytes = WriteBytes}, Transfer::PoolLimits{.buffers = 2});
        }
    }

    ~MultiProgramFixture() override {
        stepA.close();
        stepB.close();
        paramsA.buffer().close();
        paramsB.buffer().close();
        atomsA.close();
        atomsB.close();
        if (writeVersions) writeVersions->close();
        if (gpu) {
            while (!atomsA.idle() || !atomsB.idle() || (writeVersions && !writeVersions->idle())) gpu->memory().serve();
        }
        writeVersions.reset();
        rt.clearDevices();
    }

    void run(Run& run) {
        auto span = run.trace().span(Phase::Execute);
        stepA();
        if constexpr (ExecThenWrite) {
            auto& exec = rt.device("gpu0");
            auto& mem = exec.memory();
            for (int i = 0; i < WriteIters; ++i) {
                auto w = writeVersions->write(mem);
                if (w) {
                    exec.writeBytes(*w, payload);
                    writeVersions->publish(std::move(*w));
                }
                exec.serve();
            }
        } else {
            stepB();
        }
    }

    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    Tasks::Team team;
    std::shared_ptr<Wgpu::Instance> gpuInstance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    Compute::Runtime rt;
    Data::Table atomsA, atomsB;
    Data::Uniform<RtStepParams> paramsA{{.dt = 0.005f}}, paramsB{{.dt = 0.005f}};
    Compute::Compiled stepA, stepB;
    std::unique_ptr<Transfer::Versions> writeVersions;
    std::vector<std::byte> payload;
};

using MultiProgCpu = MultiProgramFixture<false, false>;
using MultiProgGpu = MultiProgramFixture<true, false>;
using MultiProgGpuExecWrite = MultiProgramFixture<true, true>;

// ============================================================================
// 3. Lifecycle / Recompile
// ============================================================================

template<bool UseGpu>
struct RecompileFixture : Lattice::Fixture {
    using Input = CountInput;
    static constexpr bool Reuse = true;
    static constexpr size_t Rows = 128;

    explicit RecompileFixture(const Input& input)
        : events(std::make_shared<Machine::Events>()), cpu({}, Transfer::DomainId{1}, events, true),
          team(Tasks::benchPool()), atoms({.parts = 2, .capacity = Rows}) {
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        if constexpr (UseGpu) {
            gpuInstance = std::make_shared<Wgpu::Instance>();
            gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
            Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
        }
        initAtomsTable(atoms, cpu.memory(), Rows);
        Compute::CompileOptions opts{.defaultDevice = UseGpu ? "gpu0" : "cpu0",
                                     .defaultVariant = UseGpu ? "wgpu" : "cpu"};
        compiled = rt.compile("recompile", makeChainFlow(input.n), opts, atoms, params);
    }

    ~RecompileFixture() override {
        compiled.close();
        params.buffer().close();
        atoms.close();
        drainGpu(gpu.get(), {&atoms});
        rt.clearDevices();
    }

    void run(Run& run) {
        auto span = run.trace().span(Phase::Prepare);
        compiled.recompile();
    }

    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    Tasks::Team team;
    std::shared_ptr<Wgpu::Instance> gpuInstance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    Compute::Runtime rt;
    Data::Table atoms;
    Data::Uniform<RtStepParams> params{{.dt = 0.005f}};
    Compute::Compiled compiled;
};

using RecompileCpu = RecompileFixture<false>;
using RecompileWgpu = RecompileFixture<true>;

// ============================================================================
// 4. Transfer / CrossDomain
// ============================================================================

template<int Mode> // 0 = all_cpu, 1 = all_gpu, 2 = hybrid cpu0 -> gpu0
struct CrossDomainFixture : Lattice::Fixture {
    using Input = CountInput;
    static constexpr bool Reuse = true;

    explicit CrossDomainFixture(const Input& input)
        : events(std::make_shared<Machine::Events>()), cpu({}, Transfer::DomainId{1}, events, true),
          team(Tasks::benchPool()), atoms({.parts = 1, .capacity = input.n}) {
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        if constexpr (Mode != 0) {
            gpuInstance = std::make_shared<Wgpu::Instance>();
            gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
            Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
        }
        initAtomsTable(atoms, cpu.memory(), input.n);
        Compute::CompileOptions opts;
        if constexpr (Mode == 0) {
            opts.defaultDevice = "cpu0";
            opts.defaultVariant = "cpu";
        } else if constexpr (Mode == 1) {
            opts.defaultDevice = "gpu0";
            opts.defaultVariant = "wgpu";
        } else {
            opts.deviceByOp["predict"] = "cpu0";
            opts.variantByOp["predict"] = "cpu";
            opts.deviceByOp["correct"] = "gpu0";
            opts.variantByOp["correct"] = "wgpu";
        }
        step = rt.compile("transfer", makeVerletFlow(), opts, atoms, params);
        step();
    }

    ~CrossDomainFixture() override {
        step.close();
        params.buffer().close();
        atoms.close();
        drainGpu(gpu.get(), {&atoms});
        rt.clearDevices();
    }

    void run(Run& run) {
        auto span = run.trace().span(Phase::Execute);
        step();
    }

    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    Tasks::Team team;
    std::shared_ptr<Wgpu::Instance> gpuInstance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    Compute::Runtime rt;
    Data::Table atoms;
    Data::Uniform<RtStepParams> params{{.dt = 0.005f}};
    Compute::Compiled step;
};

using TransferAllCpu = CrossDomainFixture<0>;
using TransferAllGpu = CrossDomainFixture<1>;
using TransferHybrid = CrossDomainFixture<2>;

} // namespace

BENCH_GROUP(Dispatch) { bench.config.sizes = {1, 8, 32}; }
BENCH_WORK(Dispatch, StepOverhead, CountInput, "per-step Compute::Runtime dispatch overhead for N ops") {
    work.input([](size_t n) { return CountInput{n}; });
}
BENCH_IMPLEMENTATION(Dispatch, StepOverhead, "direct_cpu", DirectCpuDispatch) {
    impl.measure([](DirectCpuDispatch& f, Run& run) { return f.run(run); });
}
BENCH_IMPLEMENTATION(Dispatch, StepOverhead, "runtime_cpu", DispatchCpu) {
    impl.measure([](DispatchCpu& f, Run& run) { f.run(run); });
}
BENCH_IMPLEMENTATION(Dispatch, StepOverhead, "runtime_cpu_timed", DispatchCpuTimed) {
    impl.measure([](DispatchCpuTimed& f, Run& run) { f.run(run); });
}
BENCH_IMPLEMENTATION(Dispatch, StepOverhead, "runtime_wgpu", DispatchWgpu) {
    impl.measure([](DispatchWgpu& f, Run& run) { f.run(run); });
}

BENCH_GROUP(MultiProgram) { bench.config.sizes = {1'000, 100'000, 1'000'000}; }
BENCH_WORK(MultiProgram, SharedRuntime, CountInput, "2 programs sharing one single-owner Compute::Runtime") {
    work.input([](size_t n) { return CountInput{n}; });
}
BENCH_IMPLEMENTATION(MultiProgram, SharedRuntime, "cpu_2prog", MultiProgCpu) {
    impl.measure([](MultiProgCpu& f, Run& run) { f.run(run); });
}
BENCH_IMPLEMENTATION(MultiProgram, SharedRuntime, "gpu_2prog", MultiProgGpu) {
    impl.measure([](MultiProgGpu& f, Run& run) { f.run(run); });
}
BENCH_IMPLEMENTATION(MultiProgram, SharedRuntime, "gpu_exec_then_write", MultiProgGpuExecWrite) {
    impl.measure([](MultiProgGpuExecWrite& f, Run& run) { f.run(run); });
}

BENCH_GROUP(Lifecycle) { bench.config.sizes = {1, 8, 32}; }
BENCH_WORK(Lifecycle, Recompile, CountInput, "Compiled::recompile() cost for N ops across 2 parts") {
    work.input([](size_t n) { return CountInput{n}; });
}
BENCH_IMPLEMENTATION(Lifecycle, Recompile, "cpu", RecompileCpu) {
    impl.measure([](RecompileCpu& f, Run& run) { f.run(run); });
}
BENCH_IMPLEMENTATION(Lifecycle, Recompile, "wgpu_warm", RecompileWgpu) {
    impl.measure([](RecompileWgpu& f, Run& run) { f.run(run); });
}

BENCH_GROUP(Transfer) { bench.config.sizes = {1'000, 100'000, 1'000'000}; }
BENCH_WORK(Transfer, CrossDomain, CountInput,
           "Verlet predict+correct: all-CPU, all-GPU resident, and hybrid CPU->GPU") {
    work.input([](size_t n) { return CountInput{n}; });
}
BENCH_IMPLEMENTATION(Transfer, CrossDomain, "all_cpu", TransferAllCpu) {
    impl.measure([](TransferAllCpu& f, Run& run) { f.run(run); });
}
BENCH_IMPLEMENTATION(Transfer, CrossDomain, "all_gpu", TransferAllGpu) {
    impl.measure([](TransferAllGpu& f, Run& run) { f.run(run); });
}
BENCH_IMPLEMENTATION(Transfer, CrossDomain, "hybrid_cpu_gpu", TransferHybrid) {
    impl.measure([](TransferHybrid& f, Run& run) { f.run(run); });
}
