#include <lattice-test/Tests.hpp>

#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <tuple>
#include <vector>

#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <compute/Parity.hpp>
#include <compute/Runtime.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <data/Uniform.hpp>
#include <glm/vec3.hpp>
#include <integrators-cpu/Kdk.hpp>
#include <integrators-cpu/Register.hpp>
#include <integrators-cpu/Verlet.hpp>
#include <integrators-wgpu/Kdk.hpp>
#include <integrators-wgpu/Register.hpp>
#include <integrators-wgpu/Verlet.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Pool.hpp>
#include <tasks/Team.hpp>

namespace {

struct ForceLaw { float cx = 0.0f, cy = 0.0f, cz = 0.0f, spring = 0.0f; };
static_assert(Data::WgslUniformCompatible<ForceLaw>);

/// Силы шага с накоплением `Sum<Force>`: рантайм сам обнуляет `Force`, интеграторы этого не делают.
struct TestForces { using Signature = void(const Pos&, const ForceLaw&, Compute::Sum<Force>); };

void testForcesCpu(Compute::CpuPass& pass, const Data::Cpu::Field<Pos>& pos, const ForceLaw& law,
                   Compute::Sum<Data::Cpu::Field<Force>> force) {
    const auto [px, py, pz] = pos.columns();
    auto [fx, fy, fz] = force.columns();
    for (size_t i = pass.begin(); i < pass.end(); ++i) {
        fx[i] += law.cx - law.spring * px[i];
        fy[i] += law.cy - law.spring * py[i];
        fz[i] += law.cz - law.spring * pz[i];
    }
}

void writeVec3(Data::Table& atoms, Transfer::DomainAPI& host, size_t part, auto tag,
               const std::vector<glm::vec3>& values) {
    using Tag = decltype(tag);
    auto& field = atoms.field<Tag>(part);
    auto w = field.write(host);
    auto view = Data::Cpu::write<Tag>(*w, values.size());
    for (size_t i = 0; i < values.size(); ++i) {
        view.column(0)[i] = values[i].x;
        view.column(1)[i] = values[i].y;
        view.column(2)[i] = values[i].z;
    }
    field.publish(std::move(*w));
}

template<class Tag>
glm::vec3 readVec3(Data::Table& atoms, size_t part, size_t row) {
    const auto snap = atoms.field<Tag>(part).source().latest();
    REQUIRE(snap.has_value(), "field initialized");
    const auto view = Data::Cpu::read<Tag>(snap->read(), atoms.rows(part));
    return {view.column(0)[row], view.column(1)[row], view.column(2)[row]};
}

void populateRandom(Data::Table& atoms, Transfer::DomainAPI& host, size_t rows) {
    std::mt19937 rng(42);
    std::uniform_real_distribution<float> dist(-2.0f, 2.0f);
    std::uniform_real_distribution<float> mass(0.25f, 2.5f);
    for (size_t p = 0; p < atoms.count(); ++p) {
        atoms.setRows(p, rows);
        auto fill = [&]<class Tag>(bool isMass) {
            auto w = atoms.field<Tag>(p).write(host);
            auto v = Data::Cpu::write<Tag>(*w, rows);
            for (size_t a = 0; a < Data::Field<Tag>::columns; ++a)
                for (size_t i = 0; i < rows; ++i) v.column(a)[i] = isMass ? mass(rng) : dist(rng);
            atoms.field<Tag>(p).publish(std::move(*w));
        };
        fill.operator()<Pos>(false);
        fill.operator()<Vel>(false);
        fill.operator()<Force>(false);
        fill.operator()<InvMass>(true);
    }
}

auto verletPredictFn() {
    auto fn = Compute::fn<Integrators::VerletPredict>("predict");
    fn.impl("scalar", Integrators::Cpu::verletPredictScalar);
    fn.impl("avx2", Integrators::Cpu::verletPredictAvx2, Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA);
    fn.impl("wgpu", Integrators::Wgpu::verletPredict, &Integrators::Wgpu::kVerletPredictShader);
    return fn;
}

auto verletCorrectFn() {
    auto fn = Compute::fn<Integrators::VerletCorrect>("correct");
    fn.impl("scalar", Integrators::Cpu::verletCorrectScalar);
    fn.impl("avx2", Integrators::Cpu::verletCorrectAvx2, Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA);
    fn.impl("wgpu", Integrators::Wgpu::verletCorrect, &Integrators::Wgpu::kVerletCorrectShader);
    return fn;
}

auto kdkKickDriftFn() {
    auto fn = Compute::fn<Integrators::KdkKickDrift>("kick_drift");
    fn.impl("scalar", Integrators::Cpu::kdkKickDriftScalar);
    fn.impl("avx2", Integrators::Cpu::kdkKickDriftAvx2, Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA);
    fn.impl("wgpu", Integrators::Wgpu::kdkKickDrift, &Integrators::Wgpu::kKdkKickDriftShader);
    return fn;
}

auto kdkKickFn() {
    auto fn = Compute::fn<Integrators::KdkKick>("kick");
    fn.impl("scalar", Integrators::Cpu::kdkKickScalar);
    fn.impl("avx2", Integrators::Cpu::kdkKickAvx2, Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA);
    fn.impl("wgpu", Integrators::Wgpu::kdkKick, &Integrators::Wgpu::kKdkKickShader);
    return fn;
}

Compute::Function makeVerletFlow(bool withForces = false) {
    Compute::Function flow("verlet");
    flow.add(verletPredictFn());
    if (withForces) {
        auto forces = Compute::fn<TestForces>("forces");
        forces.impl("scalar", testForcesCpu);
        flow.add(forces);
    }
    flow.add(verletCorrectFn());
    return flow;
}

Compute::Function makeKdkFlow(bool withForces = false) {
    Compute::Function flow("kdk");
    flow.add(kdkKickDriftFn());
    if (withForces) {
        auto forces = Compute::fn<TestForces>("forces");
        forces.impl("scalar", testForcesCpu);
        flow.add(forces);
    }
    flow.add(kdkKickFn());
    return flow;
}

struct CpuWorld {
    std::shared_ptr<Machine::Events> events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 1, 1};
    Compute::Runtime rt;
    Data::Table atoms;
    Data::Uniform<Integrators::StepParams> stepParams;
    Data::Uniform<ForceLaw> law;

    CpuWorld(std::vector<glm::vec3> pos, std::vector<glm::vec3> vel, float invMass, ForceLaw forceLaw, float dt)
        : atoms({.parts = 1, .capacity = pos.size()}), stepParams({.dt = dt}), law(forceLaw) {
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        atoms.add<Pos>({.buffers = 3});
        atoms.add<Vel>({.buffers = 3});
        atoms.add<Force>({.buffers = 3});
        atoms.add<InvMass>({.buffers = 2});
        atoms.setRows(0, pos.size());
        std::vector<glm::vec3> force;
        for (const auto& x : pos)
            force.push_back({law.value().cx - law.value().spring * x.x, law.value().cy - law.value().spring * x.y,
                             law.value().cz - law.value().spring * x.z});
        writeVec3(atoms, cpu.memory(), 0, Pos{}, pos);
        writeVec3(atoms, cpu.memory(), 0, Vel{}, vel);
        writeVec3(atoms, cpu.memory(), 0, Force{}, force);
        auto m = atoms.field<InvMass>(0).write(cpu.memory());
        std::ranges::fill(Data::Cpu::write<InvMass>(*m, pos.size()).column(), invMass);
        atoms.field<InvMass>(0).publish(std::move(*m));
    }
    ~CpuWorld() {
        law.buffer().close();
        stepParams.buffer().close();
        atoms.close();
    }
};

void checkConstantForce(const Compute::Function& flow) {
    CpuWorld world{{{0, 0, 0}}, {{1, 0, 0}}, 0.5f, {0, 4, 0, 0}, 0.1f};
    Compute::CompileOptions opts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};
    auto step = world.rt.compile("const_force", flow, opts, world.atoms, world.stepParams, world.law);
    step.run(50);
    step.close();

    const float t = 5.0f;
    const auto x = readVec3<Pos>(world.atoms, 0, 0);
    const auto v = readVec3<Vel>(world.atoms, 0, 0);
    REQUIRE((std::abs(x.x - t) < 1e-4f && std::abs(x.y - 0.5f * 2.0f * t * t) < 1e-3f),
            "position under a constant force");
    REQUIRE(std::abs(v.y - 2.0f * t) < 1e-4f, "velocity under a constant force");
}

void checkHybridFlow(Compute::Runtime& rt, Data::Table& atoms, Data::Uniform<Integrators::StepParams>& params,
                     const Compute::Function& flow, const char* firstOp, const char* secondOp,
                     uint64_t expectedInPlace) {
    const auto saved = Compute::Detail::readFloatSnapshot(atoms, rt);

    Compute::CompileOptions refOpts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};
    auto ref = rt.compile("hybrid/ref", flow, refOpts, atoms, params);
    ref();
    REQUIRE((ref.inPlaceReuses() == expectedInPlace && ref.cowFallbacks() == 0),
            "Vel& executes in-place across all parts on CPU");
    ref.close();
    const auto expected = Compute::Detail::readFloatSnapshot(atoms, rt);

    Compute::Detail::restoreFloatSnapshot(atoms, saved, rt);
    Compute::CompileOptions hybridOpts;
    hybridOpts.deviceByOp = {{firstOp, "cpu0"}, {secondOp, "gpu0"}};
    hybridOpts.variantByOp = {{firstOp, "scalar"}, {secondOp, "wgpu"}};
    auto hybrid = rt.compile("hybrid/run", flow, hybridOpts, atoms, params);
    hybrid();
    REQUIRE(hybrid.crossDomainCopies() > 0, "automatic cross-domain transfer inserted");
    hybrid.close();
    const auto actual = Compute::Detail::readFloatSnapshot(atoms, rt);

    REQUIRE(actual.size() == expected.size());
    for (size_t s = 0; s < actual.size(); ++s) {
        REQUIRE(actual[s].size() == expected[s].size());
        for (size_t i = 0; i < actual[s].size(); ++i)
            REQUIRE(std::abs(actual[s][i] - expected[s][i]) <= 1e-5f + 1e-5f * std::abs(expected[s][i]),
                    "hybrid output matches CPU scalar reference");
    }
    Compute::Detail::restoreFloatSnapshot(atoms, saved, rt);
}

} // namespace

TEST(Integrators_verletFollowsConstantForce, Lattice::Fixture) { checkConstantForce(makeVerletFlow(true)); }
TEST(Integrators_kdkFollowsConstantForce, Lattice::Fixture) { checkConstantForce(makeKdkFlow(true)); }

TEST(Integrators_kdkMatchesVerletOnSpring, Lattice::Fixture) {
    const auto run = [](const Compute::Function& flow) {
        CpuWorld world{{{1, 0, 0}}, {{0, 0, 0}}, 1.0f, {0, 0, 0, 1.0f}, 0.05f};
        Compute::CompileOptions opts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};
        auto step = world.rt.compile("spring", flow, opts, world.atoms, world.stepParams, world.law);
        step.run(400);
        step.close();
        return std::pair{readVec3<Pos>(world.atoms, 0, 0).x, readVec3<Vel>(world.atoms, 0, 0).x};
    };
    const auto kdk = run(makeKdkFlow(true));
    const auto verlet = run(makeVerletFlow(true));
    REQUIRE((std::abs(kdk.first - verlet.first) < 1e-4f && std::abs(kdk.second - verlet.second) < 1e-4f),
            "same trajectory");
    const float energy = 0.5f * (kdk.first * kdk.first + kdk.second * kdk.second);
    REQUIRE(std::abs(energy - 0.5f) < 1e-2f, "energy of the spring is kept");
}

TEST(Integrators_threadsMatchSingleThread, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 1, 1};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);

    Data::Table atoms{{.parts = 2, .capacity = 256}};
    atoms.add<Pos>({.buffers = 3});
    atoms.add<Vel>({.buffers = 3});
    atoms.add<Force>({.buffers = 2});
    atoms.add<InvMass>({.buffers = 2});
    populateRandom(atoms, cpu.memory(), 200);
    Data::Uniform<Integrators::StepParams> params{{.dt = 0.005f}};
    const auto initial = Compute::Detail::readFloatSnapshot(atoms, rt);

    std::vector<const char*> variants = {"scalar"};
    constexpr uint64_t kAvx2Mask = uint64_t(Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA);
    if ((rt.device("cpu0").capsMask() & kAvx2Mask) == kAvx2Mask) variants.push_back("avx2");
    for (const auto& flow : {makeVerletFlow(), makeKdkFlow()}) {
        for (const char* variant : variants) {
            Compute::Detail::restoreFloatSnapshot(atoms, initial, rt);
            team.workers = 1;
            auto single = rt.compile("mt/1", flow, {.defaultDevice = "cpu0", .defaultVariant = variant}, atoms, params);
            single();
            single.close();
            const auto expected = Compute::Detail::readFloatSnapshot(atoms, rt);

            Compute::Detail::restoreFloatSnapshot(atoms, initial, rt);
            team.workers = 4;
            auto multi = rt.compile("mt/4", flow, {.defaultDevice = "cpu0", .defaultVariant = variant}, atoms, params);
            multi();
            multi.close();
            const auto actual = Compute::Detail::readFloatSnapshot(atoms, rt);

            REQUIRE(actual == expected, "multi-threaded result matches single-threaded bit-for-bit");
        }
    }
    params.buffer().close();
    atoms.close();
}

TEST(Integrators_backendParityAndHybrid, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 4, 16};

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
        atoms.add<Pos>({.buffers = 3});
        atoms.add<Vel>({.buffers = 3});
        atoms.add<Force>({.buffers = 2});
        atoms.add<InvMass>({.buffers = 2});
        populateRandom(atoms, cpu.memory(), 200);
        Data::Uniform<Integrators::StepParams> params{{.dt = 0.005f}};

        const Compute::ParityOptions parityOpts{.absTol = 1e-5f, .relTol = 1e-5f};
        const auto check = [&](const auto& fn, const char* name) {
            const auto report = Compute::verifyBackendParity(rt, fn, atoms, parityOpts, params);
            REQUIRE((!report.entries.empty() && report.allPassed()), name);
        };
        check(verletPredictFn(), "predict");
        check(verletCorrectFn(), "correct");
        check(kdkKickDriftFn(), "kick_drift");
        check(kdkKickFn(), "kick");

        if (hasGpu) {
            checkHybridFlow(rt, atoms, params, makeVerletFlow(), "predict", "correct", atoms.count());
            checkHybridFlow(rt, atoms, params, makeKdkFlow(), "kick_drift", "kick", 2 * atoms.count());
        }

        params.buffer().close();
        atoms.close();
    }
    if (hasGpu) {
        REQUIRE(Wgpu::errorCount() == gpuErrorsBefore, "no WGPU validation errors");
        rt.removeDevice("gpu0");
    }
}

TEST(Integrators_syncInvMassCpuAndWgpuParity, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Pool pool{2};
    Tasks::Team team{pool, 2, 16};

    std::shared_ptr<Wgpu::Instance> gpuInstance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    bool hasGpu = false;
    try {
        gpuInstance = std::make_shared<Wgpu::Instance>();
        gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
        hasGpu = true;
    } catch (const std::exception&) { hasGpu = false; }

    const uint64_t gpuErrorsBefore = hasGpu ? Wgpu::errorCount() : 0;
    {
        Compute::Runtime rt;
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        if (hasGpu) Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
        Integrators::Cpu::registerKernels(rt);
        Integrators::Wgpu::registerKernels(rt);

        Data::Table atoms{{.parts = 2, .capacity = 64}};
        atoms.add<DataId>({.buffers = 2});
        atoms.add<InvMass>({.buffers = 2});
        for (size_t p = 0; p < 2; ++p) {
            atoms.setRows(p, 8);
            auto wid = atoms.field<DataId>(p).write(cpu.memory());
            auto vid = Data::Cpu::write<DataId>(*wid, 8);
            for (size_t i = 0; i < 8; ++i) vid.column()[i] = uint32_t((p * 8 + i) % 4);
            atoms.field<DataId>(p).publish(std::move(*wid));
            auto wim = atoms.field<InvMass>(p).write(cpu.memory());
            auto vim = Data::Cpu::write<InvMass>(*wim, 8);
            std::ranges::fill(vim.column(), -1.0f);
            atoms.field<InvMass>(p).publish(std::move(*wim));
        }

        Data::Table masses{{.parts = 1, .capacity = 16}};
        masses.add<ElementMass>({.buffers = 2});
        auto setMasses = [&](std::span<const float> vals) {
            masses.setRows(0, vals.size());
            auto w = masses.field<ElementMass>(0).write(cpu.memory());
            auto v = Data::Cpu::write<ElementMass>(*w, vals.size());
            for (size_t i = 0; i < vals.size(); ++i) v.column()[i] = vals[i];
            masses.field<ElementMass>(0).publish(std::move(*w));
        };

        auto fn = Compute::fn<Integrators::SyncInvMass>("sync_mass");
        auto checkExpected = [&](std::string_view dev, std::span<const float> expectedByMod4) {
            auto compiled = rt.compile("sync", fn, {.defaultDevice = std::string(dev)}, atoms, masses);
            compiled();
            compiled.close();
            for (size_t p = 0; p < 2; ++p) {
                auto& ver = atoms.field<InvMass>(p);
                auto snap = ver.source().latest();
                REQUIRE(snap.has_value());
                auto d = ver.read(*snap, cpu.memory());
                while (d.completion().status() == Transfer::Completion::Status::Pending) {
                    rt.serveAll();
                    cpu.memory().serve();
                }
                d.completion().requireReady();
                auto view = Data::Cpu::read<InvMass>(d.read(), 8);
                for (size_t i = 0; i < 8; ++i) {
                    const float exp = expectedByMod4[(p * 8 + i) % 4];
                    REQUIRE(std::fabs(view.column()[i] - exp) < 1e-6f);
                }
            }
        };

        // Empty ElementMass -> unit-mass (1.0f) fallback.
        setMasses({});
        const std::array<float, 4> unit{1.0f, 1.0f, 1.0f, 1.0f};
        checkExpected("cpu0", unit);
        if (hasGpu) checkExpected("gpu0", unit);

        // Populated ElementMass: [2.0, 0.0 (pinned), 4.0]; id 3 is out-of-range -> 0.0.
        const std::array<float, 3> tableMass{2.0f, 0.0f, 4.0f};
        const std::array<float, 4> expected{0.5f, 0.0f, 0.25f, 0.0f};
        setMasses(tableMass);
        checkExpected("cpu0", expected);
        if (hasGpu) checkExpected("gpu0", expected);

        masses.close();
        atoms.close();
        if (hasGpu) rt.removeDevice("gpu0");
    }
    if (hasGpu) REQUIRE(Wgpu::errorCount() == gpuErrorsBefore, "no WGPU validation errors");
}
