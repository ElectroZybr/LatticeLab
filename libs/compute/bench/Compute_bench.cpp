#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <lbm-runner/Metrics/MemoryTraffic.hpp>

#include <compute/Runtime.hpp>
#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <data/Uniform.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <random>
#include <tuple>

#if defined(__x86_64__)
#include <immintrin.h>
#endif

namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;

struct Atoms { size_t n; };

namespace Fields {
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
} // namespace Fields

struct StepParams { float dt = 0.005f; };
using PrevForce = Compute::Initial<Fields::Force>;

struct VerletPredict {
    using Signature = void(const Fields::Pos&, Compute::Write<Fields::Pos>, const Fields::Vel&, const PrevForce&,
                           const Fields::InvMass&, const StepParams&);
};
struct VerletCorrect {
    using Signature = void(Fields::Vel&, const Fields::Force&, const PrevForce&, const Fields::InvMass&,
                           const StepParams&);
};

namespace CpuViews {
using Pos = Data::Cpu::Field<Fields::Pos>;
using Vel = Data::Cpu::Field<Fields::Vel>;
using Force = Data::Cpu::Field<Fields::Force>;
using InvMass = Data::Cpu::Field<Fields::InvMass>;
using PrevForce = Compute::Initial<Force>;
} // namespace CpuViews

namespace WgpuViews {
using Pos = Data::Wgpu::Field<Fields::Pos>;
using Vel = Data::Wgpu::Field<Fields::Vel>;
using Force = Data::Wgpu::Field<Fields::Force>;
using InvMass = Data::Wgpu::Field<Fields::InvMass>;
using PrevForce = Compute::Initial<Force>;
} // namespace WgpuViews

void predictScalar(Compute::CpuPass& pass, const CpuViews::Pos& prevPos, Compute::Write<CpuViews::Pos> pos,
                   const CpuViews::Vel& vel, const CpuViews::PrevForce& prevForce, const CpuViews::InvMass& invMass,
                   const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto invM = invMass.column();
    const float dt = p.dt, halfDt = 0.5f * dt;
    for (size_t a = 0; a < CpuViews::Pos::ColumnCount; ++a) {
        const auto x0 = prevPos.column(a), v = vel.column(a), f = prevForce.column(a);
        auto x1 = pos.column(a);
        for (size_t i = begin; i < end; ++i) x1[i] = x0[i] + (v[i] + f[i] * invM[i] * halfDt) * dt;
    }
}

void correctScalar(Compute::CpuPass& pass, CpuViews::Vel& vel, const CpuViews::Force& force,
                   const CpuViews::PrevForce& prevForce, const CpuViews::InvMass& invMass, const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto invM = invMass.column();
    const float halfDt = 0.5f * p.dt;
    for (size_t a = 0; a < CpuViews::Vel::ColumnCount; ++a) {
        auto v = vel.column(a);
        const auto f = force.column(a), pf = prevForce.column(a);
        for (size_t i = begin; i < end; ++i) v[i] += (pf[i] + f[i]) * (halfDt * invM[i]);
    }
}

#if defined(__x86_64__)
COMPUTE_TARGET_AVX2 void predictAvx2(Compute::CpuPass& pass, const CpuViews::Pos& prevPos,
                                     Compute::Write<CpuViews::Pos> pos, const CpuViews::Vel& vel,
                                     const CpuViews::PrevForce& prevForce, const CpuViews::InvMass& invMass,
                                     const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const float* invM = invMass.column().data();
    const float dt = p.dt, halfDt = 0.5f * dt;
    const __m256 vDt = _mm256_set1_ps(dt), vHalf = _mm256_set1_ps(halfDt);
    for (size_t a = 0; a < CpuViews::Pos::ColumnCount; ++a) {
        const float* x0 = prevPos.column(a).data();
        const float* v = vel.column(a).data();
        const float* f = prevForce.column(a).data();
        float* x1 = pos.column(a).data();
        size_t i = begin;
        for (; i + 8 <= end; i += 8) {
            const __m256 a_i = _mm256_mul_ps(_mm256_loadu_ps(f + i), _mm256_loadu_ps(invM + i));
            const __m256 v_h = _mm256_fmadd_ps(a_i, vHalf, _mm256_loadu_ps(v + i));
            _mm256_storeu_ps(x1 + i, _mm256_fmadd_ps(v_h, vDt, _mm256_loadu_ps(x0 + i)));
        }
        for (; i < end; ++i) x1[i] = x0[i] + (v[i] + f[i] * invM[i] * halfDt) * dt;
    }
}

COMPUTE_TARGET_AVX2 void correctAvx2(Compute::CpuPass& pass, CpuViews::Vel& vel, const CpuViews::Force& force,
                                     const CpuViews::PrevForce& prevForce, const CpuViews::InvMass& invMass,
                                     const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const float* invM = invMass.column().data();
    const __m256 vHalf = _mm256_set1_ps(0.5f * p.dt);
    for (size_t a = 0; a < CpuViews::Vel::ColumnCount; ++a) {
        float* v = vel.column(a).data();
        const float* f = force.column(a).data();
        const float* pf = prevForce.column(a).data();
        size_t i = begin;
        for (; i + 8 <= end; i += 8) {
            const __m256 sumF = _mm256_add_ps(_mm256_loadu_ps(pf + i), _mm256_loadu_ps(f + i));
            const __m256 scale = _mm256_mul_ps(vHalf, _mm256_loadu_ps(invM + i));
            _mm256_storeu_ps(v + i, _mm256_fmadd_ps(sumF, scale, _mm256_loadu_ps(v + i)));
        }
        for (; i < end; ++i) v[i] += (pf[i] + f[i]) * (0.5f * p.dt * invM[i]);
    }
}
#endif

inline const ::Wgpu::ShaderSpec kPredictShader{
    .moduleDir = COMPUTE_BENCH_SHADERS, .file = "VerletPredict.wgsl", .workgroupSize = 64};
inline const ::Wgpu::ShaderSpec kCorrectShader{
    .moduleDir = COMPUTE_BENCH_SHADERS, .file = "VerletCorrect.wgsl", .workgroupSize = 64};

void predictWgpu(Compute::WgpuPass& pass, const WgpuViews::Pos& prevPos, Compute::Write<WgpuViews::Pos> pos,
                 const WgpuViews::Vel& vel, const WgpuViews::PrevForce& prevForce, const WgpuViews::InvMass& invMass,
                 const Data::Wgpu::Uniform<StepParams>& p) {
    struct PartInfo { uint32_t rows, capacity; };
    pass.dispatch(kPredictShader, pass.rows(), prevPos, pos, vel, prevForce, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(pos.capacity())});
}

void correctWgpu(Compute::WgpuPass& pass, WgpuViews::Vel& vel, const WgpuViews::Force& force,
                 const WgpuViews::PrevForce& prevForce, const WgpuViews::InvMass& invMass,
                 const Data::Wgpu::Uniform<StepParams>& p) {
    struct PartInfo { uint32_t rows, capacity; };
    pass.dispatch(kCorrectShader, pass.rows(), vel, force, prevForce, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(vel.capacity())});
}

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
    fill.operator()<Fields::Pos>(false);
    fill.operator()<Fields::Vel>(false);
    fill.operator()<Fields::Force>(false);
    fill.operator()<Fields::InvMass>(true);
}

/// Имитация старого пути с `Data::carry` (выделенная версия выхода `Vel` + обнуление `Force`).
struct CarryBaseline : Lattice::Fixture {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    explicit CarryBaseline(const Input& input)
        : n(input.n), team(Tasks::benchPool()), events(std::make_shared<Machine::Events>()),
          cpu({}, Transfer::DomainId{1}, events, true), atoms({.parts = 1, .capacity = input.n}) {
        atoms.add<Fields::Pos>({.buffers = 3});
        atoms.add<Fields::Vel>({.buffers = 3});
        atoms.add<Fields::Force>({.buffers = 3});
        atoms.add<Fields::InvMass>({.buffers = 2});
        populateTable(atoms, cpu.memory(), n);
        pos = atoms.field<Fields::Pos>(0).source().latest()->read();
        vel = atoms.field<Fields::Vel>(0).source().latest()->read();
        force = atoms.field<Fields::Force>(0).source().latest()->read();
        invMass = atoms.field<Fields::InvMass>(0).source().latest()->read();
        nextPos = atoms.field<Fields::Pos>(0).write(cpu.memory());
        cleared = atoms.field<Fields::Force>(0).write(cpu.memory());
        nextVel = atoms.field<Fields::Vel>(0).write(cpu.memory());
    }
    ~CarryBaseline() override {
        pos.reset(), vel.reset(), force.reset(), invMass.reset();
        nextPos.reset(), cleared.reset(), nextVel.reset();
        atoms.close();
    }
    void run(Run& run) {
        team.workers = uint32_t(run.value<Tasks::Workers>());
        auto execute = run.trace().span(Phase::Execute);
        const float dt = 0.005f, halfDt = 0.5f * dt;
        const auto p0 = Data::Cpu::read<Fields::Pos>(*pos, n);
        const auto v0 = Data::Cpu::read<Fields::Vel>(*vel, n);
        const auto f0 = Data::Cpu::read<Fields::Force>(*force, n);
        const auto invM = Data::Cpu::read<Fields::InvMass>(*invMass, n);
        auto p1 = Data::Cpu::write<Fields::Pos>(*nextPos, n);
        auto fc = Data::Cpu::write<Fields::Force>(*cleared, n);
        auto v1 = Data::Cpu::write<Fields::Vel>(*nextVel, n);
        team.forRows(n, [&](size_t begin, size_t end) {
            Data::Cpu::carry(p1, p0, begin, end);
            Data::Cpu::carry(fc, f0, begin, end);
            for (size_t a = 0; a < 3; ++a) {
                const auto x = p0.column(a), v = v0.column(a), f = f0.column(a), im = invM.column();
                auto xo = p1.column(a), fo = fc.column(a);
                for (size_t i = begin; i < end; ++i) {
                    xo[i] = x[i] + (v[i] + f[i] * im[i] * halfDt) * dt;
                    fo[i] = 0.0f;
                }
            }
        });
        team.forRows(n, [&](size_t begin, size_t end) {
            Data::Cpu::carry(v1, v0, begin, end);
            for (size_t a = 0; a < 3; ++a) {
                const auto v = v0.column(a), f = f0.column(a), im = invM.column();
                auto vo = v1.column(a);
                for (size_t i = begin; i < end; ++i) vo[i] = v[i] + (f[i] + f[i]) * (halfDt * im[i]);
            }
        });
    }
    size_t n;
    Tasks::Team team;
    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    Data::Table atoms;
    std::optional<Transfer::ReadLease> pos, vel, force, invMass;
    std::optional<Transfer::WriteLease> nextPos, cleared, nextVel;
};

template<const char* DeviceId, const char* Variant>
struct ComputeVerletFixture : Lattice::Fixture {
    using Input = Atoms;
    static constexpr bool Reuse = true;
    explicit ComputeVerletFixture(const Input& input)
        : events(std::make_shared<Machine::Events>()), cpu({}, Transfer::DomainId{1}, events, true),
          team(Tasks::benchPool()), atoms({.parts = 1, .capacity = input.n}) {
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        if (std::string_view(DeviceId) == "gpu0") {
            gpuInstance = std::make_shared<Wgpu::Instance>();
            gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
            Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
        }
        atoms.add<Fields::Pos>({.buffers = 3});
        atoms.add<Fields::Vel>({.buffers = 2});
        atoms.add<Fields::Force>({.buffers = 2});
        atoms.add<Fields::InvMass>({.buffers = 2});
        populateTable(atoms, cpu.memory(), input.n);

        auto predict = Compute::fn<VerletPredict>("predict");
        predict.impl("scalar", predictScalar);
#if defined(__x86_64__)
        predict.impl("avx2", predictAvx2, Compute::CpuCaps::AVX2);
#endif
        predict.impl("wgpu", predictWgpu, &kPredictShader);

        auto correct = Compute::fn<VerletCorrect>("correct");
        correct.impl("scalar", correctScalar);
#if defined(__x86_64__)
        correct.impl("avx2", correctAvx2, Compute::CpuCaps::AVX2);
#endif
        correct.impl("wgpu", correctWgpu, &kCorrectShader);

        Compute::Function stepFn("step");
        stepFn.add(predict);
        stepFn.add(correct);
        Compute::CompileOptions opts{.defaultDevice = DeviceId, .defaultVariant = Variant};
        step = rt.compile("bench.verlet", stepFn, opts, atoms, params);
        // Прогрев перед замером (особенно важно для резидентности данных на GPU).
        step();
    }
    ~ComputeVerletFixture() override {
        step.close();
        params.buffer().close();
        atoms.close();
        if (gpu) {
            while (!atoms.idle()) gpu->memory().serve();
            rt.removeDevice("gpu0");
        }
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
    Data::Uniform<StepParams> params{{.dt = 0.005f}};
    Compute::Compiled step;
};

constexpr char kCpu0[] = "cpu0";
constexpr char kGpu0[] = "gpu0";
constexpr char kScalar[] = "scalar";
constexpr char kAvx2[] = "avx2";
constexpr char kWgpu[] = "wgpu";
using ScalarVerlet = ComputeVerletFixture<kCpu0, kScalar>;
using Avx2Verlet = ComputeVerletFixture<kCpu0, kAvx2>;
using WgpuVerlet = ComputeVerletFixture<kGpu0, kWgpu>;

} // namespace

BENCH_GROUP(Compute) {
    bench.config.sizes = {1'000, 100'000, 1'000'000};
    bench.stages.add<Lattice::Benchmarks::MemoryTraffic>().samples(10);
}

BENCH_WORK(Compute, Verlet, Atoms, "velocity Verlet: predict and correct of N particles") {
    work.input([](size_t n) { return Atoms{n}; });
}

BENCH_IMPLEMENTATION(Compute, Verlet, "carry", CarryBaseline) {
    impl.axis<Tasks::Workers>();
    impl.measure([](CarryBaseline& step, Run& run) { step.run(run); });
}

BENCH_IMPLEMENTATION(Compute, Verlet, "scalar", ScalarVerlet) {
    impl.axis<Tasks::Workers>();
    impl.measure([](ScalarVerlet& step, Run& run) { step.run(run); });
}

#if defined(__x86_64__)
BENCH_IMPLEMENTATION(Compute, Verlet, "avx2", Avx2Verlet) {
    impl.axis<Tasks::Workers>();
    impl.measure([](Avx2Verlet& step, Run& run) { step.run(run); });
}
#endif

BENCH_IMPLEMENTATION(Compute, Verlet, "wgpu", WgpuVerlet) {
    impl.measure([](WgpuVerlet& step, Run& run) { step.run(run); });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
