#include <lattice-test/Tests.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <string_view>
#include <tuple>
#include <vector>

#include <compute/Parity.hpp>
#include <compute/Runtime.hpp>
#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <data/Buffer.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <data/Uniform.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Pool.hpp>
#include <tasks/Team.hpp>

#if defined(__x86_64__)
#include <immintrin.h>
#endif

namespace {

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

struct BumpPos { using Signature = void(Fields::Pos&); };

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

void verletPredictScalar(Compute::CpuPass& pass, const CpuViews::Pos& prevPos, Compute::Write<CpuViews::Pos> pos,
                         const CpuViews::Vel& vel, const CpuViews::PrevForce& prevForce,
                         const CpuViews::InvMass& invMass, const StepParams& p) {
    const size_t begin = pass.begin(), end = pass.end();
    const auto invM = invMass.column();
    const float dt = p.dt, halfDt = 0.5f * dt;
    for (size_t a = 0; a < CpuViews::Pos::ColumnCount; ++a) {
        const auto x0 = prevPos.column(a), v = vel.column(a), f = prevForce.column(a);
        auto x1 = pos.column(a);
        for (size_t i = begin; i < end; ++i) x1[i] = x0[i] + (v[i] + f[i] * invM[i] * halfDt) * dt;
    }
}

void verletCorrectScalar(Compute::CpuPass& pass, CpuViews::Vel& vel, const CpuViews::Force& force,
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
COMPUTE_TARGET_AVX2 void verletPredictAvx2(Compute::CpuPass& pass, const CpuViews::Pos& prevPos,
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

COMPUTE_TARGET_AVX2 void verletCorrectAvx2(Compute::CpuPass& pass, CpuViews::Vel& vel, const CpuViews::Force& force,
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
    .moduleDir = COMPUTE_TESTS_SHADERS, .file = "VerletPredict.wgsl", .workgroupSize = 64};

inline const ::Wgpu::ShaderSpec kCorrectShader{
    .moduleDir = COMPUTE_TESTS_SHADERS, .file = "VerletCorrect.wgsl", .workgroupSize = 64};

void verletPredictWgpu(Compute::WgpuPass& pass, const WgpuViews::Pos& prevPos, Compute::Write<WgpuViews::Pos> pos,
                       const WgpuViews::Vel& vel, const WgpuViews::PrevForce& prevForce,
                       const WgpuViews::InvMass& invMass, const Data::Wgpu::Uniform<StepParams>& p) {
    struct PartInfo { uint32_t rows, capacity; };
    pass.dispatch(kPredictShader, pass.rows(), prevPos, pos, vel, prevForce, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(pos.capacity())});
}

void verletCorrectWgpu(Compute::WgpuPass& pass, WgpuViews::Vel& vel, const WgpuViews::Force& force,
                       const WgpuViews::PrevForce& prevForce, const WgpuViews::InvMass& invMass,
                       const Data::Wgpu::Uniform<StepParams>& p) {
    struct PartInfo { uint32_t rows, capacity; };
    pass.dispatch(kCorrectShader, pass.rows(), vel, force, prevForce, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(vel.capacity())});
}

void bumpPosScalar(Compute::CpuPass& pass, CpuViews::Pos& pos) {
    for (size_t a = 0; a < CpuViews::Pos::ColumnCount; ++a) {
        auto col = pos.column(a);
        for (size_t i = pass.begin(); i < pass.end(); ++i) col[i] += 1.0f;
    }
}

void fillAtoms(Data::Table& atoms, Transfer::DomainAPI& host, size_t rowsPerPart) {
    std::mt19937 rng(42);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    for (size_t part = 0; part < atoms.count(); ++part) {
        atoms.setRows(part, rowsPerPart);
        auto fillField = [&]<class Tag>(bool unit) {
            if (!atoms.findByTypeKey(Lattice::typeKey<Tag>())) return;
            auto w = atoms.field<Tag>(part).write(host);
            auto v = Data::Cpu::write<Tag>(*w, rowsPerPart);
            for (size_t a = 0; a < Data::Field<Tag>::columns; ++a)
                for (size_t i = 0; i < rowsPerPart; ++i) v.column(a)[i] = unit ? 1.0f : dist(rng);
            atoms.field<Tag>(part).publish(std::move(*w));
        };
        fillField.operator()<Fields::Pos>(false);
        fillField.operator()<Fields::Vel>(false);
        fillField.operator()<Fields::Force>(false);
        fillField.operator()<Fields::InvMass>(true);
    }
}

template<class F>
bool throws(F&& fn) {
    try {
        fn();
    } catch (const Lattice::ExceptionBase&) { return true; }
    return false;
}

// Пользовательский тип вне `libs/compute` — создаётся без `Compute::Runtime&`.
class Grid2D {
public:
    Grid2D(uint32_t w, uint32_t h, size_t tiles)
        : w_(w), h_(h),
          cells_({.parts = tiles, .bytes = uint64_t(w) * h * sizeof(float), .alignment = 64, .schema = 0x47524944}) {}

    uint32_t width() const noexcept { return w_; }
    uint32_t height() const noexcept { return h_; }
    Data::Buffer& buffer() noexcept { return cells_; }

    struct CpuView {
        float* data = nullptr;
        uint32_t w = 0, h = 0;
        float& at(uint32_t x, uint32_t y) noexcept { return data[y * w + x]; }
        const float& at(uint32_t x, uint32_t y) const noexcept { return data[y * w + x]; }
    };

private:
    uint32_t w_, h_;
    Data::Buffer cells_;
};

} // namespace

template<>
struct Compute::ResourceTraits<Grid2D> {
    static Compute::BoundResource bind(Grid2D& grid) {
        auto b = Compute::ResourceTraits<Data::Buffer>::bind(grid.buffer());
        b.slots[0].typeKey = Lattice::typeKey<Grid2D>();
        b.slots[0].name = "Grid2D";
        return b;
    }
};

template<>
struct Compute::UnwrapView<Grid2D::CpuView> {
    using type = Grid2D;
    static constexpr bool isField = false;
    static constexpr bool isUniform = false;
};

template<>
struct Compute::ViewTraits<Grid2D::CpuView, Compute::CpuBackend> {
    static Grid2D::CpuView make(const Compute::CpuArgBinding& b, size_t /*part*/, void* /*userObj*/) {
        // Размер стороны квадратного тайла выводится из байтов буфера.
        const uint32_t side = uint32_t(std::lround(std::sqrt(double(b.bytes / sizeof(float)))));
        return {reinterpret_cast<float*>(b.data), side, side};
    }
};

namespace {
struct FillGrid { using Signature = void(Compute::Write<Grid2D>); };

void fillGridPart(Compute::CpuPass& pass, Compute::Write<Grid2D::CpuView> grid) {
    // Почастный режим: проверяем доступность `pass.team()` и запись во весь тайл.
    REQUIRE(pass.team().pool().threads() >= 1);
    for (uint32_t y = 0; y < grid->h; ++y)
        for (uint32_t x = 0; x < grid->w; ++x) grid->at(x, y) = float(pass.part() * 100 + y * grid->w + x);
}

TEST(Compute_signature_catalog_and_lifetime, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Team team{cpu.pool()};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);

    // Регистрация сторонней реализации напрямую в едином каталоге `Runtime`.
    rt.registerImpl<BumpPos>("scalar", bumpPosScalar);
    auto bump = Compute::fn<BumpPos>("bump");

    // Выводимый `Compute::fn("name", func)` без описания `Desc`.
    auto derivedBump = Compute::fn("derived_bump", bumpPosScalar);
    REQUIRE(derivedBump.signature.size() == 1);

    // Проверка времени жизни: уничтожение `Table` до вызова `compiled()` бросает исключение.
    Compute::Compiled compiled;
    {
        Data::Table temp{{.parts = 1, .capacity = 64}};
        temp.add<Fields::Pos>({.buffers = 1});
        fillAtoms(temp, cpu.memory(), 16);
        compiled = rt.compile("bump.temp", bump, temp);
        compiled();
    }
    REQUIRE(throws([&] { compiled(); }), "destroyed resource caught immediately");
    compiled.close();
}

TEST(Compute_custom_grid2d_part_level_mode, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Team team{cpu.pool()};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);

    Grid2D grid{8, 8, 2};
    grid.buffer().setMeta(0, {.owned = 64, .total = 64});
    grid.buffer().setMeta(1, {.owned = 64, .total = 64});

    auto fill = Compute::fn<FillGrid>("grid.fill");
    fill.implPart("scalar", fillGridPart);
    auto compiled = rt.compile("grid.step", fill, grid);
    compiled();
    compiled.close();

    for (size_t p = 0; p < 2; ++p) {
        const auto snap = grid.buffer().part(p).source().latest();
        REQUIRE(snap.has_value());
        const auto bytes = Transfer::Cpu::map(snap->read());
        const auto* data = reinterpret_cast<const float*>(bytes.data());
        REQUIRE((data[0] == float(p * 100) && data[63] == float(p * 100 + 63)));
    }
    grid.buffer().close();
}

TEST(Compute_readwrite_inplace_and_cow_fallback, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Team team{cpu.pool()};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);

    Data::Table atoms{{.parts = 1, .capacity = 64}};
    atoms.add<Fields::Pos>({.buffers = 2});
    fillAtoms(atoms, cpu.memory(), 16);

    auto bump = Compute::fn<BumpPos>("bump");
    bump.impl("scalar", bumpPosScalar);
    auto compiled = rt.compile("bump.step", bump, atoms);

    // 1) Без внешнего читателя: выполняется in-place (адрес `StorageAPI` не меняется).
    const auto* storageBefore = &atoms.field<Fields::Pos>(0).source().latest()->storage();
    const float xBefore =
        Data::Cpu::read<Fields::Pos>(atoms.field<Fields::Pos>(0).source().latest()->read(), 16).column(0)[0];
    compiled();
    const auto* storageAfterInPlace = &atoms.field<Fields::Pos>(0).source().latest()->storage();
    const float xAfterInPlace =
        Data::Cpu::read<Fields::Pos>(atoms.field<Fields::Pos>(0).source().latest()->read(), 16).column(0)[0];
    REQUIRE((storageAfterInPlace == storageBefore && compiled.inPlaceReuses() == 1));
    REQUIRE(std::fabs(xAfterInPlace - (xBefore + 1.0f)) < 1e-6f);

    // 2) С внешним читателем `ReadLease`: безопасный CoW-откат, снимок читателя не повреждён.
    {
        auto pinned = atoms.field<Fields::Pos>(0).source().latest()->read();
        const float xPinned = Data::Cpu::read<Fields::Pos>(pinned, 16).column(0)[0];
        compiled();
        const float xAfterCow =
            Data::Cpu::read<Fields::Pos>(atoms.field<Fields::Pos>(0).source().latest()->read(), 16).column(0)[0];
        REQUIRE((compiled.cowFallbacks() == 1 &&
                 &pinned.storage() != &atoms.field<Fields::Pos>(0).source().latest()->storage()));
        REQUIRE((std::fabs(xPinned - xAfterInPlace) < 1e-6f && std::fabs(xAfterCow - (xAfterInPlace + 1.0f)) < 1e-6f));
    }
    compiled.close();
    atoms.close();
}

TEST(Compute_verlet_parity_and_hybrid_cpu_gpu, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Team team{cpu.pool()};

    std::shared_ptr<Wgpu::Instance> gpuInstance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    bool hasGpu = false;
    try {
        gpuInstance = std::make_shared<Wgpu::Instance>();
        gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
        hasGpu = true;
    } catch (const std::exception&) { hasGpu = false; }

    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
    if (hasGpu) Compute::Wgpu::addDevice(rt, "gpu0", *gpu);

    const uint64_t gpuErrorsBefore = hasGpu ? Wgpu::errorCount() : 0;
    {
        Data::Table atoms{{.parts = 4, .capacity = 256}};
        atoms.add<Fields::Pos>({.buffers = 3});
        atoms.add<Fields::Vel>({.buffers = 3});
        atoms.add<Fields::Force>({.buffers = 2});
        atoms.add<Fields::InvMass>({.buffers = 2});
        fillAtoms(atoms, cpu.memory(), 200);
        Data::Uniform<StepParams> stepParams{{.dt = 0.005f}};

        auto predict = Compute::fn<VerletPredict>("predict");
        predict.impl("scalar", verletPredictScalar);
#if defined(__x86_64__)
        predict.impl("avx2", verletPredictAvx2, Compute::CpuCaps::AVX2);
#endif
        predict.impl("wgpu", verletPredictWgpu);

        auto correct = Compute::fn<VerletCorrect>("correct");
        correct.impl("scalar", verletCorrectScalar);
#if defined(__x86_64__)
        correct.impl("avx2", verletCorrectAvx2, Compute::CpuCaps::AVX2);
#endif
        correct.impl("wgpu", verletCorrectWgpu);

        const auto predictReport =
            Compute::verifyBackendParity(rt, predict, atoms, {.absTol = 1e-5f, .relTol = 1e-5f}, stepParams);
        REQUIRE((!predictReport.entries.empty() && predictReport.allPassed()), "VerletPredict parity across backends");

        const auto correctReport =
            Compute::verifyBackendParity(rt, correct, atoms, {.absTol = 1e-5f, .relTol = 1e-5f}, stepParams);
        REQUIRE((!correctReport.entries.empty() && correctReport.allPassed()), "VerletCorrect parity across backends");

        if (hasGpu) {
            Compute::Flow step("step");
            step.add(predict);
            step.add(correct);

            const auto saved = Compute::Detail::readFloatSnapshot(atoms, rt);

            // Эталон на cpu0
            Compute::CompileOptions refOpts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};
            auto refStep = rt.compile("verlet.ref", step, refOpts, atoms, stepParams);
            refStep();
            REQUIRE((refStep.inPlaceReuses() == 4 && refStep.cowFallbacks() == 0),
                    "Vel& executes in-place across all 4 parts on CPU");
            refStep.close();
            const auto expected = Compute::Detail::readFloatSnapshot(atoms, rt);

            // Гибридный прогон: predict на cpu0 → автоматический Transfer::Copy → correct на gpu0
            Compute::Detail::restoreFloatSnapshot(atoms, saved, rt);
            Compute::CompileOptions hybridOpts;
            hybridOpts.deviceByOp = {{"predict", "cpu0"}, {"correct", "gpu0"}};
            hybridOpts.variantByOp = {{"predict", "scalar"}, {"correct", "wgpu"}};
            auto hybridStep = rt.compile("verlet.hybrid", step, hybridOpts, atoms, stepParams);
            hybridStep();
            REQUIRE(hybridStep.crossDomainCopies() > 0, "hybrid run transferred data across domains");
            hybridStep.close();
            const auto actual = Compute::Detail::readFloatSnapshot(atoms, rt);

            REQUIRE(actual.size() == expected.size());
            float maxErr = 0.0f;
            for (size_t s = 0; s < actual.size(); ++s) {
                for (size_t i = 0; i < actual[s].size(); ++i)
                    maxErr = std::max(maxErr, std::fabs(actual[s][i] - expected[s][i]));
            }
            REQUIRE(maxErr <= 1e-5f, "hybrid cpu0+gpu0 matches scalar reference");
        }

        stepParams.buffer().close();
        atoms.close();
        if (hasGpu) {
            while (!atoms.idle() || !stepParams.buffer().idle()) gpu->memory().serve();
        }
    }
    if (hasGpu) {
        rt.removeDevice("gpu0");
        gpu->memory().close();
        while (gpu->memory().drain().status() == Transfer::Completion::Status::Pending) gpu->memory().serve();
        gpu->device().serve();
        REQUIRE(Wgpu::errorCount() == gpuErrorsBefore, "zero WGPU validation errors");
        REQUIRE(gpu->device().resources().size() == 0, gpu->device().resources().report());
    }
}

} // namespace
