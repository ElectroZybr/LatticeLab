#include <lattice-test/Tests.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include <compute/Parity.hpp>
#include <compute/Runtime.hpp>
#include <compute-cpu/Executor.hpp>
#include <compute-cpu/Halo.hpp>
#include <compute-wgpu/Executor.hpp>
#include <compute-wgpu/Halo.hpp>
#include <data/Buffer.hpp>
#include <data/CSR.hpp>
#include <data/Exchange.hpp>
#include <data/Halo.hpp>
#include <data/SendLists.hpp>
#include <data/Table.hpp>
#include <data/Tensor.hpp>
#include <data/Uniform.hpp>
#include <data-cpu/Cpu.hpp>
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
struct Mass { using type = float; };
} // namespace Fields

struct StepParams { float dt = 0.005f; };
struct ScaleParam { float factor = 1.0f; };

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
        using Resource = Grid2D;
        float* data = nullptr;
        uint32_t w = 0, h = 0;
        float& at(uint32_t x, uint32_t y) noexcept { return data[y * w + x]; }
        const float& at(uint32_t x, uint32_t y) const noexcept { return data[y * w + x]; }
    };
    CpuView view(std::span<std::byte> raw, size_t /*part*/) const noexcept {
        return {reinterpret_cast<float*>(raw.data()), w_, h_};
    }

private:
    uint32_t w_, h_;
    Data::Buffer cells_;
};

} // namespace

// Grid2D намеренно БЕЗ ручного Compute::ResourceTraits и ViewTraits — авто-связывание по `buffer()` и `view()`.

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
        predict.impl("wgpu", verletPredictWgpu, &kPredictShader);

        auto correct = Compute::fn<VerletCorrect>("correct");
        correct.impl("scalar", verletCorrectScalar);
#if defined(__x86_64__)
        correct.impl("avx2", verletCorrectAvx2, Compute::CpuCaps::AVX2);
#endif
        correct.impl("wgpu", verletCorrectWgpu, &kCorrectShader);

        const auto predictReport =
            Compute::verifyBackendParity(rt, predict, atoms, {.absTol = 1e-5f, .relTol = 1e-5f}, stepParams);
        REQUIRE((!predictReport.entries.empty() && predictReport.allPassed()), "VerletPredict parity across backends");

        const auto correctReport =
            Compute::verifyBackendParity(rt, correct, atoms, {.absTol = 1e-5f, .relTol = 1e-5f}, stepParams);
        REQUIRE((!correctReport.entries.empty() && correctReport.allPassed()), "VerletCorrect parity across backends");

        if (hasGpu) {
            Compute::Function step("step");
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

// --- Перегруженные функции, `Flow::every`, автоматическая пересборка при смене топологии ---
int gOverloadCalls = 0;

void overloadedBump(Compute::CpuPass& pass, CpuViews::Pos& pos) {
    if (pass.begin() == 0) ++gOverloadCalls;
    for (size_t a = 0; a < CpuViews::Pos::ColumnCount; ++a) {
        auto col = pos.column(a);
        for (size_t i = pass.begin(); i < pass.end(); ++i) col[i] += 1.0f;
    }
}
void overloadedBump(Compute::CpuPass&, CpuViews::Vel&) {} // перегрузка для проверки явной подсказки

TEST(Compute_overload_every_and_topology_recompile, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu0{{}, Transfer::DomainId{1}, events, true};
    Machine::CpuDevice cpu1{{}, Transfer::DomainId{2}, events, true};
    Tasks::Team team0{cpu0.pool()};
    Tasks::Team team1{cpu1.pool()};

    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu0, team0);
    Compute::Cpu::addDevice(rt, "cpu1", cpu1, team1);

    Data::Table atoms{{.parts = 1, .capacity = 64}};
    atoms.add<Fields::Pos>({.buffers = 2});
    fillAtoms(atoms, cpu0.memory(), 16);

    auto bump = Compute::fn<BumpPos>("bump");
    bump.impl<void(Compute::CpuPass&, CpuViews::Pos&)>("scalar", overloadedBump);

    Compute::Function flow("periodic");
    flow.every(3, bump);

    gOverloadCalls = 0;
    Compute::CompileOptions opts{.defaultVariant = "scalar"};
    auto compiled = rt.compile("periodic.bump", flow, opts, atoms);
    REQUIRE(!compiled.stale());
    REQUIRE(compiled.ops().empty() && compiled.triggers().size() == 1,
            "flow.every registers a conditional trigger outside regular step ops");
    REQUIRE(compiled.triggers().front().condition == "every(3)");
    const std::string initialDev = compiled.triggers().front().deviceId;
    const std::string expectedFallback = initialDev == "cpu0" ? "cpu1" : "cpu0";
    compiled.run(7); // шаги 0, 3, 6 → 3 вызова
    REQUIRE((compiled.stepCount() == 7 && gOverloadCalls == 3 && compiled.triggers().front().fires == 3));

    // Удаление выбранного устройства → план устарел; следующий запуск пересобирается на оставшееся.
    rt.removeDevice(initialDev);
    REQUIRE(compiled.stale());
    compiled(); // шаг 7 → пропуск (7 % 3 != 0), но пересборка уже случилась
    REQUIRE((!compiled.stale() && compiled.triggers().front().deviceId == expectedFallback &&
             compiled.stepCount() == 8 && compiled.triggers().front().fires == 3));
    compiled.run(2); // шаг 8 (skip), шаг 9 (run)
    REQUIRE((gOverloadCalls == 4 && compiled.stepCount() == 10 && compiled.triggers().front().fires == 4));

    compiled.close();
    atoms.close();
}

// --- `All<T>` и многостадийный `Sum<Force>` (CPU, WGPU и гибридный кросс-устройственный merge) ---
struct PairForce { using Signature = void(const Compute::All<Fields::Pos>&, Compute::Sum<Fields::Force>); };
struct WallPull { using Signature = void(const Fields::Pos&, Compute::Sum<Fields::Force>); };

void pairForceScalar(Compute::CpuPass& pass, const Compute::All<CpuViews::Pos>& allPos,
                     Compute::Sum<CpuViews::Force> force) {
    const auto [mx, my, mz] = allPos[pass.part()].columns();
    auto [fxOut, fyOut, fzOut] = force.columns();
    for (size_t i = pass.begin(); i < pass.end(); ++i) {
        float fx = 0.0f, fy = 0.0f, fz = 0.0f;
        for (size_t k = 0; k < allPos.size(); ++k) {
            const auto [ox, oy, oz] = allPos[k].columns();
            const size_t oRows = allPos[k].rows();
            for (size_t j = 0; j < oRows; ++j) {
                if (k == pass.part() && i == j) continue;
                const float dx = mx[i] - ox[j], dy = my[i] - oy[j], dz = mz[i] - oz[j];
                const float r2 = dx * dx + dy * dy + dz * dz + 1.0f;
                const float inv = 1.0f / (r2 * r2);
                fx += dx * inv;
                fy += dy * inv;
                fz += dz * inv;
            }
        }
        fxOut[i] += fx;
        fyOut[i] += fy;
        fzOut[i] += fz;
    }
}

void wallPullScalar(Compute::CpuPass& pass, const CpuViews::Pos& pos, Compute::Sum<CpuViews::Force> force) {
    for (size_t a = 0; a < CpuViews::Pos::ColumnCount; ++a) {
        const auto p = pos.column(a);
        auto f = force.column(a);
        for (size_t i = pass.begin(); i < pass.end(); ++i) f[i] += -0.5f * p[i];
    }
}

inline const ::Wgpu::ShaderSpec kPairForceShader{
    .moduleDir = COMPUTE_TESTS_SHADERS,
    .file = "PairForce.wgsl",
    .workgroupSize = 64,
};
inline const ::Wgpu::ShaderSpec kWallPullShader{
    .moduleDir = COMPUTE_TESTS_SHADERS,
    .file = "WallPull.wgsl",
    .workgroupSize = 64,
};

void pairForceWgpu(Compute::WgpuPass& pass, const Compute::All<WgpuViews::Pos>& allPos,
                   Compute::Sum<WgpuViews::Force> force) {
    struct PairInfo { uint32_t rows, otherRows, capacity, same; };
    const auto& mine = allPos[pass.part()];
    for (size_t k = 0; k < allPos.size(); ++k) {
        const auto& other = allPos[k];
        pass.dispatch(kPairForceShader, pass.rows(), mine, other, force,
                      PairInfo{uint32_t(pass.rows()), uint32_t(other.rows()), uint32_t(force.capacity()),
                               k == pass.part() ? 1u : 0u});
    }
}

void wallPullWgpu(Compute::WgpuPass& pass, const WgpuViews::Pos& pos, Compute::Sum<WgpuViews::Force> force) {
    struct PartInfo { uint32_t rows, capacity; };
    pass.dispatch(kWallPullShader, pass.rows(), pos, force,
                  PartInfo{uint32_t(pass.rows()), uint32_t(force.capacity())});
}

TEST(Compute_all_parts_and_multi_stage_sum_parity, Lattice::Fixture) {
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
        Data::Table atoms{{.parts = 4, .capacity = 128}};
        atoms.add<Fields::Pos>({.buffers = 2});
        atoms.add<Fields::Force>({.buffers = 3});
        fillAtoms(atoms, cpu.memory(), 48);

        auto pairs = Compute::fn<PairForce>("pairs");
        pairs.impl("scalar", pairForceScalar);
        pairs.impl("wgpu", pairForceWgpu);

        auto wall = Compute::fn<WallPull>("wall");
        wall.impl("scalar", wallPullScalar);
        wall.impl("wgpu", wallPullWgpu);

        Compute::Function flow("forces");
        flow.add(pairs);
        flow.add(wall);

        // Эталон на cpu0 (запускаем 2 шага подряд — проверка сброса Force в начале нового шага)
        Compute::CompileOptions cpuOpts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};
        auto cpuRun = rt.compile("forces.cpu", flow, cpuOpts, atoms);
        cpuRun.run(2);
        cpuRun.close();
        const auto expected = Compute::Detail::readFloatSnapshot(atoms, rt);

        if (hasGpu) {
            // Полный прогон на gpu0
            Compute::CompileOptions gpuOpts{.defaultDevice = "gpu0", .defaultVariant = "wgpu"};
            auto gpuRun = rt.compile("forces.gpu", flow, gpuOpts, atoms);
            gpuRun.run(2);
            gpuRun.close();
            const auto actualGpu = Compute::Detail::readFloatSnapshot(atoms, rt);

            float maxErrGpu = 0.0f;
            for (size_t s = 0; s < actualGpu.size(); ++s)
                for (size_t i = 0; i < actualGpu[s].size(); ++i)
                    maxErrGpu = std::max(maxErrGpu, std::fabs(actualGpu[s][i] - expected[s][i]));
            REQUIRE(maxErrGpu <= 1e-4f, "All<Pos> + multi-stage Sum<Force> parity on WGPU");

            // Гибридный прогон: pairs на cpu0 + wall на gpu0 (кросс-устройственный reduceBuffer)
            Compute::CompileOptions hybridOpts;
            hybridOpts.deviceByOp = {{"pairs", "cpu0"}, {"wall", "gpu0"}};
            hybridOpts.variantByOp = {{"pairs", "scalar"}, {"wall", "wgpu"}};
            auto hybridRun = rt.compile("forces.hybrid", flow, hybridOpts, atoms);
            hybridRun.run(2);
            REQUIRE(hybridRun.crossDomainCopies() > 0, "cross-device Sum<Force> merge executed");
            hybridRun.close();
            const auto actualHybrid = Compute::Detail::readFloatSnapshot(atoms, rt);

            float maxErrHybrid = 0.0f;
            for (size_t s = 0; s < actualHybrid.size(); ++s)
                for (size_t i = 0; i < actualHybrid[s].size(); ++i)
                    maxErrHybrid = std::max(maxErrHybrid, std::fabs(actualHybrid[s][i] - expected[s][i]));
            REQUIRE(maxErrHybrid <= 1e-4f, "hybrid cpu0+gpu0 Sum<Force> merge matches CPU reference");
        }

        atoms.close();
        if (hasGpu) {
            while (!atoms.idle()) gpu->memory().serve();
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

// --- Внутристадийная свёртка N → 1 (`Sum<KineticEnergy>` в `Data::Uniform`) ---
struct KineticEnergy { float value = 0.0f; };
struct CalcKe { using Signature = void(const Fields::Vel&, const Fields::InvMass&, Compute::Sum<KineticEnergy>); };

void calcKePartCpu(Compute::CpuPass& pass, const CpuViews::Vel& vel, const CpuViews::InvMass& invMass,
                   Compute::Sum<KineticEnergy> ke) {
    const auto [vx, vy, vz] = vel.columns();
    const auto invM = invMass.column();
    double sum = 0.0;
    for (size_t i = 0; i < pass.rows(); ++i) {
        const float m = 1.0f / invM[i];
        sum += 0.5 * double(m) * (double(vx[i]) * vx[i] + double(vy[i]) * vy[i] + double(vz[i]) * vz[i]);
    }
    ke->value += float(sum);
}

inline const ::Wgpu::ShaderSpec kCalcKeShader{
    .moduleDir = COMPUTE_TESTS_SHADERS,
    .file = "CalcKe.wgsl",
    .workgroupSize = 64,
};

void calcKeWgpu(Compute::WgpuPass& pass, const WgpuViews::Vel& vel, const WgpuViews::InvMass& invMass,
                Compute::Sum<Data::Wgpu::Uniform<KineticEnergy>> ke) {
    struct PartInfo { uint32_t rows, capacity; };
    pass.dispatch(kCalcKeShader, 64, vel, invMass, ke, PartInfo{uint32_t(pass.rows()), uint32_t(vel.capacity())});
}

TEST(Compute_uniform_scalar_reduction_ke_parity, Lattice::Fixture) {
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
        atoms.add<Fields::Vel>({.buffers = 2});
        atoms.add<Fields::InvMass>({.buffers = 2});
        fillAtoms(atoms, cpu.memory(), 200);
        Data::Uniform<KineticEnergy> ke{};

        auto calcKe = Compute::fn<CalcKe>("calcKe");
        calcKe.implPart("scalar", calcKePartCpu);
        calcKe.impl("wgpu", calcKeWgpu);

        auto cpuRun = rt.compile("ke.cpu", calcKe, {.defaultDevice = "cpu0", .defaultVariant = "scalar"}, atoms, ke);
        cpuRun();
        const float expected = rt.read(ke).value;
        cpuRun.close();
        REQUIRE(expected > 0.0f);

        if (hasGpu) {
            auto gpuRun = rt.compile("ke.gpu", calcKe, {.defaultDevice = "gpu0", .defaultVariant = "wgpu"}, atoms, ke);
            gpuRun.run(2); // проверка сброса ke в 0 между шагами
            const float actual = rt.read(ke).value;
            gpuRun.close();
            const float relErr = std::fabs(actual - expected) / expected;
            REQUIRE(relErr <= 1e-4f, "WGPU tree reduction Sum<KineticEnergy> matches CPU reference");
        }

        ke.buffer().close();
        atoms.close();
        if (hasGpu) {
            while (!atoms.idle() || !ke.buffer().idle()) gpu->memory().serve();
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

// --- Обмен гало через `Data::Exchange` + `SendLists` (CPU, WGPU и гибридный cpu0 ↔ gpu0) ---
using PosPacket = Data::FieldPacket<Fields::Pos>;

struct PackPos {
    using Signature = void(const Fields::Pos&, const Data::SendLists&, Compute::Write<Compute::Outgoing<PosPacket>>);
};
struct UnpackPos { using Signature = void(const Compute::Incoming<PosPacket>&, Fields::Pos&); };

TEST(Compute_halo_exchange_cpu_wgpu_and_hybrid, Lattice::Fixture) {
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
        constexpr size_t owned = 48;
        Data::Table atoms{{.parts = 2, .capacity = 128}};
        atoms.add<Fields::Pos>({.buffers = 3});
        atoms.add<Fields::Vel>({.buffers = 2});
        fillAtoms(atoms, cpu.memory(), owned);

        // Запоминаем исходные координаты для точной проверки призрачных строк.
        std::array<std::vector<std::array<float, 3>>, 2> orig;
        for (size_t p = 0; p < 2; ++p) {
            auto r = atoms.field<Fields::Pos>(p).source().latest()->read();
            auto v = Data::Cpu::read<Fields::Pos>(r, owned);
            orig[p].resize(owned);
            for (size_t i = 0; i < owned; ++i) orig[p][i] = {v.column(0)[i], v.column(1)[i], v.column(2)[i]};
        }

        // Ребро 0: part 0 → part 1 (11 строк); Ребро 1: part 1 → part 0 (7 строк).
        const std::vector<uint32_t> send0{0, 2, 5, 7, 11, 13, 17, 19, 23, 29, 47};
        const std::vector<uint32_t> send1{1, 3, 6, 12, 24, 36, 46};

        Data::SendLists lists{2, 64};
        Data::Cpu::writeSendLists(lists, 0, cpu.memory(), std::span{&send0, 1});
        Data::Cpu::writeSendLists(lists, 1, cpu.memory(), std::span{&send1, 1});

        Data::Exchange<PosPacket> exchange{{{0, 0, 1, 0}, {1, 1, 0, 1}}, PosPacket::packetBytes(64)};

        auto pack = Compute::fn<PackPos>("pack");
        pack.implPart("scalar", Compute::Cpu::packField<Fields::Pos>);
        pack.impl("wgpu", Compute::Wgpu::packField<Fields::Pos>);

        auto unpack = Compute::fn<UnpackPos>("unpack");
        unpack.implPart("scalar", Compute::Cpu::unpackField<Fields::Pos>);
        unpack.impl("wgpu", Compute::Wgpu::unpackField<Fields::Pos>);

        Compute::Function halo("halo");
        halo.add(pack);
        halo.add(unpack);

        auto verifyGhosts = [&](const char* label) {
            REQUIRE((atoms.fieldMeta<Fields::Pos>(0).owned == owned &&
                     atoms.fieldMeta<Fields::Pos>(0).total == owned + send1.size()),
                    label);
            REQUIRE((atoms.fieldMeta<Fields::Pos>(1).owned == owned &&
                     atoms.fieldMeta<Fields::Pos>(1).total == owned + send0.size()),
                    label);
            // `Vel` не участвовал в обмене гало — его `total` не должен загрязняться.
            REQUIRE((atoms.fieldMeta<Fields::Vel>(0).total == owned && atoms.fieldMeta<Fields::Vel>(1).total == owned),
                    label);
            auto checkPart = [&](size_t dstPart, size_t srcPart, const std::vector<uint32_t>& sent) {
                auto snap = atoms.field<Fields::Pos>(dstPart).source().latest();
                auto d = atoms.field<Fields::Pos>(dstPart).read(*snap, cpu.memory());
                while (d.completion().status() == Transfer::Completion::Status::Pending) {
                    rt.serveAll();
                    cpu.memory().serve();
                }
                d.completion().requireReady();
                auto lease = d.read();
                auto bytes = Transfer::Cpu::map(lease);
                Data::Cpu::Field<const Fields::Pos> view{bytes, atoms.fieldMeta<Fields::Pos>(dstPart)};
                for (size_t k = 0; k < sent.size(); ++k) {
                    const auto& exp = orig[srcPart][sent[k]];
                    const size_t row = owned + k;
                    REQUIRE((view.column(0)[row] == exp[0] && view.column(1)[row] == exp[1] &&
                             view.column(2)[row] == exp[2]),
                            label);
                }
            };
            checkPart(0, 1, send1);
            checkPart(1, 0, send0);
        };

        // `atoms` имеет 2 части и `Vel` без гало; проверяем, что `fieldMeta<Vel>` не испорчен.
        auto runHaloCpu = [&]() {
            atoms.setMeta(0, {owned, owned});
            atoms.setMeta(1, {owned, owned});
            auto run = rt.compile("halo.cpu", halo, {.defaultDevice = "cpu0", .defaultVariant = "scalar"}, atoms, lists,
                                  exchange);
            run();
            REQUIRE(run.crossDomainCopies() == 0);
            run.close();
            verifyGhosts("CPU halo exchange");
        };
        runHaloCpu();

        if (hasGpu) {
            // 2) WGPU-only (GatherRows.wgsl + AppendRows.wgsl)
            atoms.setMeta(0, {owned, owned});
            atoms.setMeta(1, {owned, owned});
            {
                auto run = rt.compile("halo.gpu", halo, {.defaultDevice = "gpu0", .defaultVariant = "wgpu"}, atoms,
                                      lists, exchange);
                run();
                run.close();
                verifyGhosts("WGPU halo exchange");
            }

            // 3) Гибрид: part 0 на cpu0, part 1 на gpu0 (двусторонний обмен CPU ↔ GPU)
            atoms.setMeta(0, {owned, owned});
            atoms.setMeta(1, {owned, owned});
            {
                Compute::CompileOptions hybridOpts;
                hybridOpts.deviceByOp = {
                    {"pack#0", "cpu0"}, {"pack#1", "gpu0"}, {"unpack#0", "cpu0"}, {"unpack#1", "gpu0"}};
                hybridOpts.variantByOp = {
                    {"pack#0", "scalar"}, {"pack#1", "wgpu"}, {"unpack#0", "scalar"}, {"unpack#1", "wgpu"}};
                auto run = rt.compile("halo.hybrid", halo, hybridOpts, atoms, lists, exchange);
                run();
                REQUIRE(run.crossDomainCopies() > 0, "hybrid halo transferred packets across cpu0 <-> gpu0");
                verifyGhosts("Hybrid cpu0<->gpu0 halo exchange");

                // 4) Повторный шаг с пустым пакетом GPU -> CPU (count == 0 не должен читать старый заголовок).
                const std::vector<uint32_t> emptySend;
                Data::Cpu::writeSendLists(lists, 1, cpu.memory(), std::span{&emptySend, 1});
                run();
                REQUIRE(
                    (atoms.fieldMeta<Fields::Pos>(0).owned == owned && atoms.fieldMeta<Fields::Pos>(0).total == owned),
                    "GPU->CPU empty halo packet clears stale rows");
                REQUIRE((atoms.fieldMeta<Fields::Pos>(1).owned == owned &&
                         atoms.fieldMeta<Fields::Pos>(1).total == owned + send0.size()),
                        "CPU->GPU halo packet remains intact");
                run.close();
            }
        }

        exchange.close();
        lists.close();
        atoms.close();
        if (hasGpu) {
            while (!atoms.idle() || !lists.idle() || !exchange.idle()) gpu->memory().serve();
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

// --- `Data::Tensor` + `Exchange<SlicePacket<float>>` + `Data::CSR` без ручного `ResourceTraits` ---
using GridTensor = Data::Tensor<float, 2>;
using GridSlicePacket = Data::SlicePacket<float>;
using GraphCSR = Data::CSR<uint32_t, uint32_t>;

} // namespace

namespace {
struct GridSliceView {
    using Resource = GridSlicePacket;
    std::byte* data = nullptr;
    size_t bytes = 0;
    uint64_t* actualBytes = nullptr;

    static GridSliceView view(std::span<std::byte> raw, uint64_t* actual) noexcept {
        return {raw.data(), raw.size(), actual};
    }
};
} // namespace

namespace {
struct PackTensorHalo {
    using Signature = void(const GridTensor&, Compute::Write<Compute::Outgoing<GridSlicePacket>>);
};
struct UnpackTensorHalo { using Signature = void(const Compute::Incoming<GridSlicePacket>&, GridTensor&); };
struct TouchCSR { using Signature = void(const GraphCSR&, GridTensor&); };

void packSliceCpu(Compute::CpuPass& pass, const Data::Cpu::Tensor<float, 2>& src,
                  Compute::Write<Compute::Outgoing<GridSliceView>> outbox) {
    // Отправляем верхнюю строку (part 1 → 0) или нижнюю внутреннюю строку (part 0 → 1).
    const Data::SliceBox box = pass.part() == 0 ? Data::SliceBox{.offset = {2, 0, 0}, .extent = {1, 4, 1}}
                                                : Data::SliceBox{.offset = {1, 0, 0}, .extent = {1, 4, 1}};
    for (size_t e = 0; e < outbox.size(); ++e) {
        const auto bytes = Data::Cpu::packSlice(src, box, {outbox[e].data, outbox[e].bytes});
        if (outbox[e].actualBytes) *outbox[e].actualBytes = bytes;
    }
}

void unpackSliceCpu(Compute::CpuPass& pass, const Compute::Incoming<GridSliceView>& inbox,
                    Data::Cpu::Tensor<float, 2>& dst) {
    const Data::SliceBox box = pass.part() == 0 ? Data::SliceBox{.offset = {3, 0, 0}, .extent = {1, 4, 1}}
                                                : Data::SliceBox{.offset = {0, 0, 0}, .extent = {1, 4, 1}};
    for (size_t e = 0; e < inbox.size(); ++e) { Data::Cpu::unpackSlice({inbox[e].data, inbox[e].bytes}, box, dst); }
}

void touchCsrCpu(Compute::CpuPass&, const Data::Cpu::CSR<uint32_t, uint32_t>& csr, Data::Cpu::Tensor<float, 2>& dst) {
    dst(0, 0) += float(csr.nnz());
}

TEST(Compute_tensor_slice_halo_and_csr, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Team team{cpu.pool()};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);

    GridTensor grid{2, {4, 4}};
    for (size_t p = 0; p < 2; ++p) {
        auto w = grid.buffer().part(p).write(cpu.memory());
        auto b = Transfer::Cpu::map(*w);
        Data::Cpu::Tensor<float, 2> v{b.data(), b.size(), grid.dims()};
        for (uint32_t y = 0; y < 4; ++y)
            for (uint32_t x = 0; x < 4; ++x) v(y, x) = float(p * 100 + y * 10 + x);
        grid.buffer().part(p).publish(std::move(*w));
    }

    GraphCSR csr{2, 4, 8};
    for (size_t p = 0; p < 2; ++p) {
        auto w = csr.buffer().part(p).write(cpu.memory());
        auto b = Transfer::Cpu::map(*w);
        Data::Cpu::CSR<uint32_t, uint32_t> cv{b.data(), b.size(), csr.maxRows(), csr.maxNnz()};
        const std::array<uint32_t, 3> off{0, 1, 3};
        const std::array<uint32_t, 3> val{0, 1, 2};
        cv.build(off, val);
        csr.buffer().part(p).publish(std::move(*w));
    }

    Data::Exchange<GridSlicePacket> ex{{{0, 0, 1, 0}, {1, 1, 0, 1}}, GridSlicePacket::packetBytes(4)};

    auto pack = Compute::fn<PackTensorHalo>("slice.pack");
    pack.implPart("scalar", packSliceCpu);
    auto unpack = Compute::fn<UnpackTensorHalo>("slice.unpack");
    unpack.implPart("scalar", unpackSliceCpu);
    auto touch = Compute::fn<TouchCSR>("csr.touch");
    touch.implPart("scalar", touchCsrCpu);

    Compute::Function flow("tensor.halo");
    flow.add(pack).add(unpack).add(touch);
    auto compiled = rt.compile("tensor.step", flow, grid, ex, csr);
    compiled();
    compiled.close();

    auto r0 = grid.buffer().part(0).source().latest()->read();
    auto b0 = Transfer::Cpu::map(r0);
    Data::Cpu::Tensor<const float, 2> v0{b0.data(), b0.size(), grid.dims()};
    // part 0 row 3 получил row 1 от part 1 (110..113), v0(0,0) += nnz(3) → 3.0f
    REQUIRE((v0(3, 0) == 110.0f && v0(3, 3) == 113.0f && v0(0, 0) == 3.0f));

    auto r1 = grid.buffer().part(1).source().latest()->read();
    auto b1 = Transfer::Cpu::map(r1);
    Data::Cpu::Tensor<const float, 2> v1{b1.data(), b1.size(), grid.dims()};
    // part 1 row 0 получил row 2 от part 0 (20..23), затем v1(0,0) += nnz(3) → 23.0f
    REQUIRE((v1(0, 0) == 23.0f && v1(0, 3) == 23.0f));

    ex.close();
    csr.close();
    grid.close();
}

// --- Регрессионные тесты по итогам архитектурного ревью ---

struct MinReduceDesc { using Signature = void(const Fields::InvMass&, Compute::Min<Fields::Mass>); };
struct MaxReduceDesc { using Signature = void(const Fields::InvMass&, Compute::Max<Fields::Mass>); };
struct SumMassDesc { using Signature = void(const Fields::InvMass&, Compute::Sum<Fields::Mass>); };
struct WriteMassDesc { using Signature = void(Compute::Write<Fields::Mass>); };
struct BadU32MaxDesc { using Signature = void(Compute::Max<uint32_t>); };

void reduceMinCpu(Compute::CpuPass& pass, const Data::Cpu::Field<Fields::InvMass>& src,
                  Compute::Min<Data::Cpu::Field<Fields::Mass>> dst) {
    const auto s = src.column();
    auto d = dst.column();
    for (size_t i = pass.begin(); i < pass.end(); ++i) d[i] = std::min(d[i], s[i]);
}
void reduceMaxCpu(Compute::CpuPass& pass, const Data::Cpu::Field<Fields::InvMass>& src,
                  Compute::Max<Data::Cpu::Field<Fields::Mass>> dst) {
    const auto s = src.column();
    auto d = dst.column();
    for (size_t i = pass.begin(); i < pass.end(); ++i) d[i] = std::max(d[i], s[i]);
}
void reduceSumMassCpu(Compute::CpuPass& pass, const Data::Cpu::Field<Fields::InvMass>& src,
                      Compute::Sum<Data::Cpu::Field<Fields::Mass>> dst) {
    const auto s = src.column();
    auto d = dst.column();
    for (size_t i = pass.begin(); i < pass.end(); ++i) d[i] += s[i];
}
void writeMassConstCpu(Compute::CpuPass& pass, Compute::Write<Data::Cpu::Field<Fields::Mass>> dst) {
    auto d = dst.column();
    for (size_t i = pass.begin(); i < pass.end(); ++i) d[i] = 100.0f;
}
void badU32MaxCpu(Compute::CpuPass&, Compute::Max<uint32_t> dst) { *dst = 42u; }

inline const ::Wgpu::ShaderSpec kReduceElemShader{
    .moduleDir = COMPUTE_TESTS_SHADERS, .file = "ReduceElem.wgsl", .workgroupSize = 64};

void reduceMinWgpu(Compute::WgpuPass& pass, const Data::Wgpu::Field<Fields::InvMass>& src,
                   Compute::Min<Data::Wgpu::Field<Fields::Mass>> dst) {
    struct Info { uint32_t count, op, pad0, pad1; };
    pass.dispatch(kReduceElemShader, pass.rows(), src, dst, Info{uint32_t(pass.rows()), 2u, 0u, 0u});
}
void reduceMaxWgpu(Compute::WgpuPass& pass, const Data::Wgpu::Field<Fields::InvMass>& src,
                   Compute::Max<Data::Wgpu::Field<Fields::Mass>> dst) {
    struct Info { uint32_t count, op, pad0, pad1; };
    pass.dispatch(kReduceElemShader, pass.rows(), src, dst, Info{uint32_t(pass.rows()), 3u, 0u, 0u});
}

TEST(Compute_minmax_reduction_and_type_rejection, Lattice::Fixture) {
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
        Data::Table atoms{{.parts = 1, .capacity = 64}};
        atoms.add<Fields::InvMass>({.buffers = 2});
        atoms.add<Fields::Mass>({.buffers = 2});
        atoms.setRows(0, 16);
        {
            auto w = atoms.field<Fields::InvMass>(0).write(cpu.memory());
            auto v = Data::Cpu::write<Fields::InvMass>(*w, 16);
            for (size_t i = 0; i < 16; ++i) v.column()[i] = float(i) - 5.0f;
            atoms.field<Fields::InvMass>(0).publish(std::move(*w));
        }

        auto rMin = Compute::fn<MinReduceDesc>("rmin");
        rMin.impl("scalar", reduceMinCpu);
        rMin.impl("wgpu", reduceMinWgpu, &kReduceElemShader);
        auto rMax = Compute::fn<MaxReduceDesc>("rmax");
        rMax.impl("scalar", reduceMaxCpu);
        rMax.impl("wgpu", reduceMaxWgpu, &kReduceElemShader);
        auto rSum = Compute::fn<SumMassDesc>("rsum");
        rSum.impl("scalar", reduceSumMassCpu);
        auto wMass = Compute::fn<WriteMassDesc>("wmass");
        wMass.impl("scalar", writeMassConstCpu);

        auto readMass0 = [&]() {
            auto d = atoms.field<Fields::Mass>(0).read(*atoms.field<Fields::Mass>(0).source().latest(), cpu.memory());
            while (d.completion().status() == Transfer::Completion::Status::Pending) {
                rt.serveAll();
                cpu.memory().serve();
            }
            d.completion().requireReady();
            return Data::Cpu::read<Fields::Mass>(d.read(), 16).column()[0];
        };

        // Проверка `Min` (CPU / GPU / гибрид)
        Compute::Function minFlow("min.flow");
        minFlow.add(rMin).add(rMin);
        auto cMinCpu = rt.compile("min.cpu", minFlow, {.defaultDevice = "cpu0"}, atoms);
        cMinCpu();
        REQUIRE(readMass0() == -5.0f);
        cMinCpu.close();

        if (hasGpu) {
            auto cMinGpu = rt.compile("min.gpu", minFlow, {.defaultDevice = "gpu0"}, atoms);
            cMinGpu();
            REQUIRE(readMass0() == -5.0f);
            cMinGpu.close();

            Compute::Function maxFlow("max.flow");
            maxFlow.add(rMax).add(rMax);
            auto cMaxGpu = rt.compile("max.gpu", maxFlow, {.defaultDevice = "gpu0"}, atoms);
            cMaxGpu();
            REQUIRE(readMass0() == -5.0f);
            cMaxGpu.close();
        }

        // Write → Sum инициализирует 0 заново (не прибавляет к 100.0f).
        Compute::Function wsFlow("write.sum");
        wsFlow.add(wMass).add(rSum);
        auto cWs = rt.compile("ws", wsFlow, {.defaultDevice = "cpu0"}, atoms);
        cWs();
        REQUIRE(readMass0() == -5.0f);
        cWs.close();

        // Sum → Write → Sum: второй Sum также начинается с 0 (консистентно).
        Compute::Function swsFlow("sum.write.sum");
        swsFlow.add(rSum).add(wMass).add(rSum);
        auto cSws = rt.compile("sws", swsFlow, {.defaultDevice = "cpu0"}, atoms);
        cSws();
        REQUIRE(readMass0() == -5.0f);
        cSws.close();

        // Смешивание Sum → Min в одном шаге отклоняется на compile.
        Compute::Function badMix("bad.mix");
        badMix.add(rSum).add(rMin);
        bool rejectedMix = false;
        try {
            (void)rt.compile("bad.mix", badMix, atoms);
        } catch (const Lattice::ExceptionBase&) { rejectedMix = true; }
        REQUIRE(rejectedMix, "mixing Sum and Min on the same slot must be rejected");

        // Редукция не-f32 типа (uint32_t) отклоняется на compile.
        Data::Uniform<uint32_t> u32Val{0u};
        auto badType = Compute::fn<BadU32MaxDesc>("bad.u32");
        badType.implPart("scalar", badU32MaxCpu);
        bool rejectedType = false;
        try {
            (void)rt.compile("bad.type", badType, u32Val);
        } catch (const Lattice::ExceptionBase&) { rejectedType = true; }
        REQUIRE(rejectedType, "Max<uint32_t> must be rejected");

        u32Val.buffer().close();
        atoms.close();
        if (hasGpu) {
            while (!atoms.idle()) gpu->memory().serve();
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

struct ScaleTensorDesc { using Signature = void(const Compute::All<GridTensor>&, Compute::Write<Fields::Mass>); };

inline const ::Wgpu::ShaderSpec kTensorScaleShader{
    .moduleDir = COMPUTE_TESTS_SHADERS, .file = "TensorScale.wgsl", .workgroupSize = 64};

void scaleTensorWgpu(Compute::WgpuPass& pass, const Compute::All<Data::Wgpu::Tensor<float, 2>>& allSrc,
                     Compute::Write<Data::Wgpu::Field<Fields::Mass>> dst) {
    struct TensorInfo {
        uint32_t count;
        float scale;
        uint32_t pad0, pad1;
    };
    const uint32_t count = uint32_t(allSrc[pass.part()].size());
    pass.dispatch(kTensorScaleShader, count, allSrc[pass.part()], dst.get(), TensorInfo{count, 3.0f, 0u, 0u});
}

TEST(Compute_wgpu_tensor_and_all_tensor, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Team team{cpu.pool()};
    std::shared_ptr<Wgpu::Instance> gpuInstance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    try {
        gpuInstance = std::make_shared<Wgpu::Instance>();
        gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
    } catch (const std::exception& e) { SKIP(e.what()); }

    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
    Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
    const uint64_t gpuErrorsBefore = Wgpu::errorCount();
    {
        GridTensor grid{2, {4, 4}};
        Data::Table out{{.parts = 2, .capacity = 64}};
        out.add<Fields::Mass>({.buffers = 2});
        out.setRows(0, 16);
        out.setRows(1, 16);
        for (size_t p = 0; p < 2; ++p) {
            auto w = grid.buffer().part(p).write(cpu.memory());
            auto b = Transfer::Cpu::map(*w);
            Data::Cpu::Tensor<float, 2> v{b.data(), b.size(), grid.dims()};
            for (size_t i = 0; i < v.size(); ++i) v.span()[i] = float(p * 100 + i + 1);
            grid.buffer().part(p).publish(std::move(*w));
        }

        auto fn = Compute::fn<ScaleTensorDesc>("tensor.scale");
        fn.impl("wgpu", scaleTensorWgpu, &kTensorScaleShader);
        auto run = rt.compile("tensor.gpu", fn, {.defaultDevice = "gpu0"}, grid, out);
        run();
        run.close();

        for (size_t p = 0; p < 2; ++p) {
            auto d = out.field<Fields::Mass>(p).read(*out.field<Fields::Mass>(p).source().latest(), cpu.memory());
            while (d.completion().status() == Transfer::Completion::Status::Pending) {
                rt.serveAll();
                cpu.memory().serve();
            }
            d.completion().requireReady();
            auto v = Data::Cpu::read<Fields::Mass>(d.read(), 16);
            REQUIRE(v.column()[0] == float(p * 100 + 1) * 3.0f);
            REQUIRE(v.column()[15] == float(p * 100 + 16) * 3.0f);
        }
        out.close();
        grid.close();
        while (!grid.idle() || !out.idle()) gpu->memory().serve();
    }
    rt.removeDevice("gpu0");
    gpu->memory().close();
    while (gpu->memory().drain().status() == Transfer::Completion::Status::Pending) gpu->memory().serve();
    gpu->device().serve();
    REQUIRE(Wgpu::errorCount() == gpuErrorsBefore, "zero WGPU validation errors");
    REQUIRE(gpu->device().resources().size() == 0, gpu->device().resources().report());
}

struct ScaleByRefDesc {
    using Signature = void(Compute::Write<Fields::Mass>, const Fields::InvMass&, const ScaleParam&);
};
struct WriteParamDesc { using Signature = void(Compute::Write<ScaleParam>); };
struct ReadParamScaleDesc { using Signature = void(Fields::Mass&, const ScaleParam&); };
struct DoubleReadWriteDesc { using Signature = void(Fields::Mass&, const Fields::Mass&); };
struct SetMetaWriteDesc { using Signature = void(Compute::Write<Fields::Mass>); };

void scaleByRefCpu(Compute::CpuPass& pass, Compute::Write<Data::Cpu::Field<Fields::Mass>> mass,
                   const Data::Cpu::Field<Fields::InvMass>& ref, const ScaleParam& sp) {
    auto m = mass.column();
    const auto r = ref.column();
    for (size_t i = pass.begin(); i < pass.end(); ++i) m[i] = r[i] * sp.factor;
}
void writeParamCpu(Compute::CpuPass&, Compute::Write<ScaleParam> out) { out->factor = 7.0f; }
void readParamScaleCpu(Compute::CpuPass& pass, Data::Cpu::Field<Fields::Mass>& mass, const ScaleParam& sp) {
    auto m = mass.column();
    for (size_t i = pass.begin(); i < pass.end(); ++i) m[i] *= sp.factor;
}
void doubleReadWriteCpu(Compute::CpuPass& pass, Data::Cpu::Field<Fields::Mass>& dst,
                        const Data::Cpu::Field<Fields::Mass>& src) {
    auto d = dst.column();
    const auto s = src.column();
    for (size_t i = pass.begin(); i < pass.end(); ++i) d[i] = s[i] + 1.0f;
}
void setMetaWriteCpu(Compute::CpuPass&, Compute::Write<Data::Cpu::Field<Fields::Mass>> dst) {
    dst.setTotalRows(10);
    for (size_t i = 0; i < 10; ++i) dst.column()[i] = float(i + 1);
}

TEST(Compute_single_part_mixed_two_compiled_and_header_grow, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Team team{cpu.pool()};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);

    Data::Table atoms{{.parts = 2, .capacity = 64}};
    atoms.add<Fields::Mass>({.buffers = 2});
    atoms.setRows(0, 8);
    atoms.setRows(1, 8);

    // 1-частный справочник рядом с 2-частной таблицей (broadcast part 0).
    Data::Table refTable{{.parts = 1, .capacity = 64}};
    refTable.add<Fields::InvMass>({.buffers = 2});
    refTable.setRows(0, 8);
    {
        auto w = refTable.field<Fields::InvMass>(0).write(cpu.memory());
        auto v = Data::Cpu::write<Fields::InvMass>(*w, 8);
        for (size_t i = 0; i < 8; ++i) v.column()[i] = float(i + 1);
        refTable.field<Fields::InvMass>(0).publish(std::move(*w));
    }

    Data::Uniform<ScaleParam> sp{{.factor = 2.0f}};
    auto fnRef = Compute::fn<ScaleByRefDesc>("scale.ref");
    fnRef.impl("scalar", scaleByRefCpu);
    auto fnWParam = Compute::fn<WriteParamDesc>("write.param");
    fnWParam.implPart("scalar", writeParamCpu);
    auto fnRParam = Compute::fn<ReadParamScaleDesc>("read.param");
    fnRParam.impl("scalar", readParamScaleCpu);
    auto fnRW = Compute::fn<DoubleReadWriteDesc>("double.rw");
    fnRW.impl("scalar", doubleReadWriteCpu);
    auto fnMeta = Compute::fn<SetMetaWriteDesc>("set.meta");
    fnMeta.implPart("scalar", setMetaWriteCpu);

    // Два Compiled без ручного close(): writer меняет Uniform, reader НЕ должен затереть его старым dirty().
    auto cRef = rt.compile("ref", fnRef, atoms, refTable, sp);
    cRef();
    auto cW = rt.compile("wp", fnWParam, sp);
    cW(); // пишет sp.factor = 7.0f на устройстве и сбрасывает dirty()
    auto cR = rt.compile("rp", fnRParam, atoms, sp);
    cR(); // должен увидеть 7.0f, а не старые 2.0f
    {
        auto r0 = atoms.field<Fields::Mass>(0).source().latest()->read();
        auto r1 = atoms.field<Fields::Mass>(1).source().latest()->read();
        REQUIRE((Data::Cpu::read<Fields::Mass>(r0, 8).column()[0] == 14.0f &&
                 Data::Cpu::read<Fields::Mass>(r1, 8).column()[1] == 28.0f),
                "1-part broadcast and Uniform dirty() cleared after device write");
    }

    // (Mass&, const Mass&) — двухпроходная подготовка не теряет src.
    auto cRW = rt.compile("drw", fnRW, atoms);
    cRW();
    {
        auto r0 = atoms.field<Fields::Mass>(0).source().latest()->read();
        REQUIRE(Data::Cpu::read<Fields::Mass>(r0, 8).column()[0] == 15.0f);
    }

    // Write<Field>::setTotalRows пробрасывается в Table::fieldMeta (не теряется при std::move).
    auto cMeta = rt.compile("meta", fnMeta, atoms);
    cMeta();
    REQUIRE((atoms.fieldMeta<Fields::Mass>(0).total == 10 && atoms.fieldMeta<Fields::Mass>(1).total == 10));

    // Data::Cpu::grow после записи из Compute сохраняет строки (FieldSchema::Header актуален).
    Data::Cpu::grow(atoms, 128, cpu.memory());
    REQUIRE(atoms.capacity() == 128);
    {
        auto grown = Data::Cpu::latest(atoms.field<Fields::Mass>(0));
        auto cols = Data::Cpu::columns(*grown, atoms.schema(atoms.id<Fields::Mass>()));
        REQUIRE((cols.rows() == 10 && cols.column<float>(0)[9] == 10.0f));
    }

    cMeta.close();
    cRW.close();
    cR.close();
    cW.close();
    cRef.close();
    sp.buffer().close();
    refTable.close();
    atoms.close();
}

TEST(Compute_sharedRuntimeMultiplePrograms, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Team team{cpu.pool()};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);

    std::shared_ptr<::Wgpu::Instance> instance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    bool hasGpu = false;
    try {
        instance = std::make_shared<::Wgpu::Instance>();
        gpu = std::make_unique<Machine::GpuDevice>(instance, Transfer::DomainId{2}, events);
        Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
        hasGpu = true;
    } catch (const std::exception&) {}
    const uint64_t errorsBefore = hasGpu ? ::Wgpu::errorCount() : 0;

    auto initTable = [&](Data::Table& tbl, float start) {
        tbl.add<Fields::Mass>({.buffers = 2});
        tbl.setRows(0, 64);
        auto w = tbl.field<Fields::Mass>(0).write(cpu.memory());
        auto v = Data::Cpu::write<Fields::Mass>(*w, 64);
        for (size_t i = 0; i < 64; ++i) v.column()[i] = start;
        tbl.field<Fields::Mass>(0).publish(std::move(*w));
    };

    Data::Table tableA{{.parts = 1, .capacity = 64}};
    Data::Table tableB{{.parts = 1, .capacity = 64}};
    initTable(tableA, 1.0f);
    initTable(tableB, 2.0f);

    Data::Uniform<ScaleParam> spA{{.factor = 1.0f}};
    Data::Uniform<ScaleParam> spB{{.factor = 1.0f}};
    auto fnA = Compute::fn<ReadParamScaleDesc>("scaleA");
    fnA.impl("scalar", readParamScaleCpu);
    auto fnB = Compute::fn<ReadParamScaleDesc>("scaleB");
    fnB.impl("scalar", readParamScaleCpu);

    auto cA = rt.compile("progA", fnA, tableA, spA);
    auto cB = rt.compile("progB", fnB, tableB, spB);
    REQUIRE(rt.programCount() == 2 && rt.programs().size() == 2, "runtime tracks both active programs");
    REQUIRE(rt.planTables().opsSize() == 2, "shared planTables contains ops for both programs");

    for (int i = 0; i < 16; ++i) {
        cA();
        cB();
    }

    REQUIRE(cA.stepCount() == 16 && cB.stepCount() == 16);
    {
        auto rA = tableA.field<Fields::Mass>(0).source().latest()->read();
        auto rB = tableB.field<Fields::Mass>(0).source().latest()->read();
        REQUIRE(Data::Cpu::read<Fields::Mass>(rA, 64).column()[0] == 1.0f);
        REQUIRE(Data::Cpu::read<Fields::Mass>(rB, 64).column()[0] == 2.0f);
    }

    cA.close();
    REQUIRE(rt.programCount() == 1 && rt.planTables().opsSize() == 1, "closing progA unregisters it");
    cB.close();
    REQUIRE(rt.programCount() == 0 && rt.planTables().opsSize() == 0, "closing progB clears registry and planTables");

    spA.buffer().close();
    spB.buffer().close();
    tableA.close();
    tableB.close();
    rt.clearDevices();
    if (hasGpu) REQUIRE(::Wgpu::errorCount() == errorsBefore, "zero WGPU validation errors");
}

TEST(Compute_perProgramPlacementRouting, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu0{{}, Transfer::DomainId{1}, events, true};
    Machine::CpuDevice cpu1{{}, Transfer::DomainId{2}, events, true};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu0);
    Compute::Cpu::addDevice(rt, "cpu1", cpu1);

    auto initTable = [&](Data::Table& tbl, float v0) {
        tbl.add<Fields::Mass>({.buffers = 2});
        tbl.setRows(0, 8);
        auto w = tbl.field<Fields::Mass>(0).write(cpu0.memory());
        auto v = Data::Cpu::write<Fields::Mass>(*w, 8);
        for (size_t i = 0; i < 8; ++i) v.column()[i] = v0;
        tbl.field<Fields::Mass>(0).publish(std::move(*w));
    };

    Data::Table tableA{{.parts = 1, .capacity = 64}};
    Data::Table tableB{{.parts = 1, .capacity = 64}};
    initTable(tableA, 1.0f);
    initTable(tableB, 1.0f);
    Data::Uniform<ScaleParam> spA{{.factor = 1.0f}};
    Data::Uniform<ScaleParam> spB{{.factor = 1.0f}};

    auto fn = Compute::fn<ReadParamScaleDesc>("scale");
    fn.impl("scalar", readParamScaleCpu);

    rt.placement().ensureDefaultDevice("cpu0");
    auto cA = rt.compile("progA", fn, tableA, spA);
    auto cB = rt.compile("progB", fn, tableB, spB);
    REQUIRE(cA.ops()[0].deviceId == "cpu0" && cB.ops()[0].deviceId == "cpu0");

    REQUIRE(rt.placement().setOpDevice("progB", "scale", 0, "cpu1"));
    REQUIRE(rt.placement().resolve("progA", "scale", 0, "cpu0") == "cpu0",
            "per-program device override does not affect other programs");
    REQUIRE(cA.stale() && cB.stale());
    cA();
    cB();
    REQUIRE(cA.ops()[0].deviceId == "cpu0", "progA stays on cpu0");
    REQUIRE(cB.ops()[0].deviceId == "cpu1", "progB routes to cpu1");

    cA.close();
    cB.close();
    spA.buffer().close();
    spB.buffer().close();
    tableA.close();
    tableB.close();
    rt.clearDevices();
}

struct CacheTensorTag {};
using CacheTensor = Data::Tensor<float, 2>;
struct BuildCacheDesc { using Signature = void(const Fields::Mass&, const ScaleParam&, Compute::Write<CacheTensor>); };
struct ApplyCacheDesc { using Signature = void(Fields::Pos&, const CacheTensor&); };

TEST(Compute_whenChangedAndSinglePartLeaf, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Team team{cpu.pool(), 1, 64};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);

    static int buildCalls = 0;
    buildCalls = 0;
    auto buildCache = +[](Compute::CpuPass&, const Data::Cpu::Field<Fields::Mass>& ref, const ScaleParam& sp,
                          Compute::Write<Data::Cpu::Tensor<float, 2>> cache) {
        ++buildCalls;
        const float base = ref.rows() > 0 ? ref.column()[0] : 0.0f;
        for (float& v : cache->span()) v = base * sp.factor;
    };
    auto applyCache = +[](Compute::CpuPass& pass, CpuViews::Pos& pos, const Data::Cpu::Tensor<float, 2>& cache) {
        const float v = cache(0, 0);
        auto x = pos.column<Fields::Pos::X>();
        for (size_t i = pass.begin(); i < pass.end(); ++i) x[i] += v;
    };

    Data::Table atoms{{.parts = 2, .capacity = 64}};
    atoms.add<Fields::Pos>({.buffers = 2});
    fillAtoms(atoms, cpu.memory(), 8);

    Data::Table refTable{{.parts = 1, .capacity = 16}};
    refTable.add<Fields::Mass>({.buffers = 2});
    auto writeRef = [&](float v) {
        refTable.setRows(0, 1);
        auto w = refTable.field<Fields::Mass>(0).write(cpu.memory());
        Data::Cpu::write<Fields::Mass>(*w, 1).column()[0] = v;
        refTable.field<Fields::Mass>(0).publish(std::move(*w));
    };
    writeRef(2.0f);

    Data::Uniform<ScaleParam> sp{{.factor = 3.0f}};
    CacheTensor cache{1, {4, 4}};

    auto buildFn = Compute::fn<BuildCacheDesc>("build_cache");
    buildFn.implPart("scalar", buildCache);
    auto applyFn = Compute::fn<ApplyCacheDesc>("apply_cache");
    applyFn.impl("scalar", applyCache);

    Compute::Function flow("cached");
    flow.whenChanged(buildFn);
    flow.add(applyFn);
    flow.bind(atoms).bind(refTable).bind(sp).bind(cache);

    auto compiled = rt.compile("cached.step", flow);
    REQUIRE(compiled.ops().size() == 2, "regular step ops exclude conditional triggers");
    for (const auto& op : compiled.ops()) REQUIRE(op.stageName == "apply_cache");
    REQUIRE(compiled.triggers().size() == 1, "1-part trigger compiles once even inside a 2-part program");
    REQUIRE(compiled.triggers().front().name == "build_cache" && compiled.triggers().front().condition == "on_change" &&
            compiled.triggers().front().part == 0 && compiled.triggers().front().ops == 1);

    // Step 1: runs build_cache once. Steps 2..4: skips build_cache completely.
    compiled.run(4);
    REQUIRE(buildCalls == 1 && compiled.triggers().front().fires == 1,
            "whenChanged runs once on initial inputs and skips steady steps");

    const auto progs = rt.programs();
    REQUIRE(progs.size() == 1);
    bool sawTensorSlot = false;
    for (const auto& d : progs[0].data) {
        if (d.kind == "tensor" && d.rows == 16 && d.version == 1) sawTensorSlot = true;
    }
    REQUIRE(sawTensorSlot, "Data::Tensor slot exposes kind='tensor', element count, and version");

    // Editing uniform wakes build_cache once, then skips again.
    sp.set({.factor = 5.0f});
    compiled.run(3);
    REQUIRE(buildCalls == 2 && compiled.triggers().front().fires == 2,
            "updating uniform triggers whenChanged exactly once");

    // Editing lookup table wakes build_cache once, then skips again.
    writeRef(4.0f);
    compiled.run(3);
    REQUIRE(buildCalls == 3 && compiled.triggers().front().fires == 3,
            "updating lookup table triggers whenChanged exactly once");

    compiled.close();
    cache.close();
    sp.buffer().close();
    refTable.close();
    atoms.close();
    rt.clearDevices();
}

struct MidCache { float value = 0.0f; };
struct NestedStageADesc { using Signature = void(const Fields::Mass&, const ScaleParam&, Compute::Write<MidCache>); };
struct NestedStageBDesc { using Signature = void(const MidCache&, Compute::Write<CacheTensor>); };

TEST(Compute_nestedTriggerFlowAndConsumerColocation, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu0{{}, Transfer::DomainId{1}, events, true};
    Machine::CpuDevice cpu1{{}, Transfer::DomainId{2}, events, true};
    Tasks::Team team0{cpu0.pool(), 1, 64};
    Tasks::Team team1{cpu1.pool(), 1, 64};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu0, team0);
    Compute::Cpu::addDevice(rt, "cpu1", cpu1, team1);
    rt.placement().setDefaultDevice("cpu0");

    static int stageACalls = 0;
    static int stageBCalls = 0;
    stageACalls = 0;
    stageBCalls = 0;
    auto stageA = +[](Compute::CpuPass&, const Data::Cpu::Field<Fields::Mass>& ref, const ScaleParam& sp,
                      Compute::Write<MidCache> mid) {
        ++stageACalls;
        const float base = ref.rows() > 0 ? ref.column()[0] : 0.0f;
        mid.get().value = base * sp.factor;
    };
    auto stageB = +[](Compute::CpuPass&, const MidCache& mid, Compute::Write<Data::Cpu::Tensor<float, 2>> cache) {
        ++stageBCalls;
        for (float& v : cache->span()) v = mid.value * 2.0f;
    };
    auto applyCache = +[](Compute::CpuPass& pass, CpuViews::Pos& pos, const Data::Cpu::Tensor<float, 2>& cache) {
        const float v = cache(0, 0);
        auto x = pos.column<Fields::Pos::X>();
        for (size_t i = pass.begin(); i < pass.end(); ++i) x[i] += v;
    };

    Data::Table atoms{{.parts = 2, .capacity = 64}};
    atoms.add<Fields::Pos>({.buffers = 2});
    fillAtoms(atoms, cpu0.memory(), 8);

    Data::Table refTable{{.parts = 1, .capacity = 16}};
    refTable.add<Fields::Mass>({.buffers = 2});
    refTable.setRows(0, 1);
    {
        auto w = refTable.field<Fields::Mass>(0).write(cpu0.memory());
        Data::Cpu::write<Fields::Mass>(*w, 1).column()[0] = 2.0f;
        refTable.field<Fields::Mass>(0).publish(std::move(*w));
    }

    Data::Uniform<ScaleParam> sp{{.factor = 3.0f}};
    Data::Uniform<MidCache> mid{{.value = 0.0f}};
    CacheTensor cache{1, {4, 4}};

    auto fnA = Compute::fn<NestedStageADesc>("stage_a");
    fnA.implPart("scalar", stageA);
    auto fnB = Compute::fn<NestedStageBDesc>("stage_b");
    fnB.implPart("scalar", stageB);
    auto applyFn = Compute::fn<ApplyCacheDesc>("apply_cache");
    applyFn.impl("scalar", applyCache);

    Compute::Function prep("prep");
    prep.add(fnA).add(fnB);
    {
        bool leafRejected = false;
        try {
            auto badLeaf = fnA;
            badLeaf.add(fnB);
        } catch (const std::exception&) { leafRejected = true; }
        bool compRejected = false;
        try {
            auto badComp = prep;
            badComp.implPart("scalar", stageA);
        } catch (const std::exception&) { compRejected = true; }
        REQUIRE(leafRejected && compRejected, "Function rejects mixing leaf impls with composite steps");
    }

    Compute::Function flow("nested");
    flow.when(Compute::Trigger::onChange(), prep);
    flow.add(applyFn);
    flow.bind(atoms).bind(refTable).bind(sp).bind(mid).bind(cache);

    // Pin regular consumer ops to cpu1 while defaultDevice remains cpu0.
    rt.placement().setOpDevice("nested.step", "apply_cache", 0, "cpu1");
    rt.placement().setOpDevice("nested.step", "apply_cache", 1, "cpu1");

    Compute::CompileOptions opts{.defaultVariant = "scalar"};
    auto compiled = rt.compile("nested.step", flow, opts);
    REQUIRE(compiled.ops().size() == 2, "regular ops contain only apply_cache");
    REQUIRE(compiled.triggers().size() == 1);
    const auto& trig0 = compiled.triggers().front();
    REQUIRE(trig0.name == "prep" && trig0.condition == "on_change" && trig0.ops == 2 && trig0.part == 0);
    REQUIRE(trig0.deviceId == "cpu1",
            "nested trigger group auto-colocates onto its consumer device (cpu1) instead of defaultDevice (cpu0)");

    // Step 1 fires both stage_a and stage_b once; internal MidCache write must NOT re-trigger steps 2..4.
    compiled.run(4);
    REQUIRE((stageACalls == 1 && stageBCalls == 1 && compiled.triggers().front().fires == 1),
            "nested trigger evaluates external inputs once and ignores internal intermediate outputs");

    // Updating external input fires both stages together exactly once.
    sp.set({.factor = 5.0f});
    compiled.run(3);
    REQUIRE((stageACalls == 2 && stageBCalls == 2 && compiled.triggers().front().fires == 2));

    // Explicitly pinning the trigger back to cpu0 (== defaultDevice) with forceKeep overrides consumer colocation,
    // preserves trigger fire counters AND lastInputStamps (no spurious re-fire on unchanged inputs!).
    for (const auto& stage : compiled.triggers().front().stageNames)
        rt.placement().setOpDevice("nested.step", stage, 0, "cpu0", /*forceKeep=*/true);
    compiled.recompile();
    REQUIRE((compiled.triggers().front().deviceId == "cpu0" && compiled.triggers().front().fires == 2),
            "explicit trigger override beats consumer auto-colocation and preserves fires across recompile");

    compiled.run(2);
    REQUIRE((stageACalls == 2 && stageBCalls == 2 && compiled.triggers().front().fires == 2),
            "recompiling with unchanged inputs does not spuriously re-fire on_change trigger");

    const uint64_t copiesBefore = compiled.crossDomainCopies();
    sp.set({.factor = 7.0f});
    compiled.run(2);
    REQUIRE((stageACalls == 3 && stageBCalls == 3 && compiled.triggers().front().fires == 3 &&
             compiled.crossDomainCopies() > copiesBefore),
            "pinned cpu0 trigger fires once and transfers CacheTensor to cpu1 consumer");

    compiled.close();
    cache.close();
    mid.buffer().close();
    sp.buffer().close();
    refTable.close();
    atoms.close();
    rt.clearDevices();
}

} // namespace
