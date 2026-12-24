#include <lattice-test/Tests.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include <boundaries-cpu/Register.hpp>
#include <boundaries-wgpu/Register.hpp>
#include <boundaries/Domain.hpp>
#include <boundaries/WallLaws.hpp>
#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <compute/Parity.hpp>
#include <compute/Runtime.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <data/Uniform.hpp>
#include <forcefields-cpu/Register.hpp>
#include <forcefields-wgpu/Register.hpp>
#include <forcefields/Pairs.hpp>
#include <geometry/Shape.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Pool.hpp>
#include <tasks/Team.hpp>

namespace {

struct PosRows {
    std::vector<float> x, y, z;
    std::vector<uint32_t> ids;
};
struct ForceRows { std::vector<float> x, y, z; };

void uploadPositions(Data::Table& atoms, Transfer::DomainAPI& host, const std::vector<size_t>& partRows,
                     const PosRows& pos) {
    size_t offset = 0;
    for (size_t p = 0; p < partRows.size(); ++p) {
        const size_t n = partRows[p];
        atoms.setRows(p, n);
        auto wp = atoms.field<Pos>(p).write(host);
        auto vp = Data::Cpu::write<Pos>(*wp, n);
        for (size_t i = 0; i < n; ++i) {
            vp.column<Pos::X>()[i] = pos.x[offset + i];
            vp.column<Pos::Y>()[i] = pos.y[offset + i];
            vp.column<Pos::Z>()[i] = pos.z[offset + i];
        }
        atoms.field<Pos>(p).publish(std::move(*wp));

        auto wid = atoms.field<DataId>(p).write(host);
        auto vid = Data::Cpu::write<DataId>(*wid, n);
        for (size_t i = 0; i < n; ++i) vid.column()[i] = pos.ids.empty() ? 0u : pos.ids[offset + i];
        atoms.field<DataId>(p).publish(std::move(*wid));

        auto wf = atoms.field<Force>(p).write(host);
        auto vf = Data::Cpu::write<Force>(*wf, n);
        for (size_t i = 0; i < n; ++i) {
            vf.column<Force::X>()[i] = 99.0f;
            vf.column<Force::Y>()[i] = -99.0f;
            vf.column<Force::Z>()[i] = 99.0f;
        }
        atoms.field<Force>(p).publish(std::move(*wf));
        offset += n;
    }
}

void uploadElements(Data::Table& elements, Transfer::DomainAPI& host,
                    std::span<const std::pair<float, float>> sigmaEps) {
    elements.setRows(0, sigmaEps.size());
    auto w = elements.field<ElementLj>(0).write(host);
    auto v = Data::Cpu::write<ElementLj>(*w, sigmaEps.size());
    for (size_t i = 0; i < sigmaEps.size(); ++i) {
        v.column<ElementLj::Sigma>()[i] = sigmaEps[i].first;
        v.column<ElementLj::Epsilon>()[i] = sigmaEps[i].second;
    }
    elements.field<ElementLj>(0).publish(std::move(*w));
}

ForceRows downloadForces(Data::Table& atoms, Compute::Runtime& rt) {
    auto& hostExec = rt.hostExecutor();
    auto& host = hostExec.memory();
    ForceRows out;
    for (size_t p = 0; p < atoms.count(); ++p) {
        const size_t n = atoms.rows(p);
        auto& ver = atoms.field<Force>(p);
        const auto snap = ver.source().latest();
        REQUIRE(snap.has_value(), "force initialized");
        auto d = ver.read(*snap, host);
        while (d.completion().status() == Transfer::Completion::Status::Pending) {
            rt.serveAll();
            host.serve();
        }
        d.completion().requireReady();
        const auto view = Data::Cpu::read<Force>(d.read(), n);
        for (size_t i = 0; i < n; ++i) {
            out.x.push_back(view.column<Force::X>()[i]);
            out.y.push_back(view.column<Force::Y>()[i]);
            out.z.push_back(view.column<Force::Z>()[i]);
        }
    }
    return out;
}

bool closeEnough(const ForceRows& a, const ForceRows& b, float absTol, float relTol) {
    if (a.x.size() != b.x.size() || a.y.size() != b.y.size() || a.z.size() != b.z.size()) return false;
    auto ok = [&](const std::vector<float>& u, const std::vector<float>& v) {
        for (size_t i = 0; i < u.size(); ++i) {
            const float err = std::fabs(u[i] - v[i]);
            if (std::isnan(err) || err > absTol + relTol * std::fabs(v[i])) return false;
        }
        return true;
    };
    return ok(a.x, b.x) && ok(a.y, b.y) && ok(a.z, b.z);
}

bool anyNonZero(const ForceRows& f, float eps = 1e-3f) {
    for (size_t i = 0; i < f.x.size(); ++i)
        if (std::fabs(f.x[i]) > eps || std::fabs(f.y[i]) > eps || std::fabs(f.z[i]) > eps) return true;
    return false;
}

} // namespace

TEST(ForceFields_compute_cpu_matches_reference_across_parts, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 1, 1};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);

    const Geometry::Space space{glm::vec3(-10.0f), glm::vec3(20.0f), glm::bvec3(true, false, false)};
    const ForceFields::LjParams lj{.epsilon = 1.0f, .sigma = 2.0f, .cutoff = 5.0f};

    PosRows pos;
    for (size_t i = 0; i < 10; ++i) {
        const float t = float(i) * 1.3f;
        pos.x.push_back(i == 0 ? -9.5f : (i == 9 ? 9.5f : 4.0f * std::cos(t)));
        pos.y.push_back(4.0f * std::sin(t));
        pos.z.push_back(0.5f * float(i));
    }

    Data::Table atoms{{.parts = 2, .capacity = 64}};
    atoms.add<Pos>({.buffers = 2});
    atoms.add<DataId>({.buffers = 2});
    atoms.add<Force>({.buffers = 2});
    uploadPositions(atoms, cpu.memory(), {6, 4}, pos);

    Data::Table elements{{.parts = 1, .capacity = 16}};
    elements.add<ElementLj>({.buffers = 2});
    const std::array<std::pair<float, float>, 2> species{{{2.0f, 1.0f}, {3.0f, 4.0f}}};
    uploadElements(elements, cpu.memory(), species);

    ForceFields::Cpu::registerKernels(rt);
    Data::Uniform<Boundaries::SpaceBox> box{Boundaries::SpaceBox::from(space)};
    ForceFields::LennardJonesForce ljForce{2.5f};

    Compute::CompileOptions opts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};
    auto compiled = rt.compile("pairs/cpu", ljForce.function(), opts, atoms, elements, box);
    REQUIRE(compiled.ops().size() == 2, "regular ops contain only the 2 lj parts");
    for (const auto& op : compiled.ops()) REQUIRE(op.stageName == "lj");
    REQUIRE(compiled.triggers().size() == 1 && compiled.triggers().front().name == "mix_lj" &&
                compiled.triggers().front().part == 0 && compiled.triggers().front().condition == "on_change",
            "mix_lj compiles once as a single-part on_change trigger for 2-part atoms");
    compiled();
    REQUIRE(compiled.triggers().front().fires == 1);
    const ForceRows got = downloadForces(atoms, rt);
    compiled.close();

    ForceRows expected;
    expected.x.assign(10, 0.0f);
    expected.y.assign(10, 0.0f);
    expected.z.assign(10, 0.0f);
    ForceFields::Cpu::addPairForces(lj, space, {pos.x, pos.y, pos.z}, {expected.x, expected.y, expected.z}, 0, 10);

    REQUIRE(anyNonZero(expected), "pairs pushed");
    REQUIRE(got.x == expected.x && got.y == expected.y && got.z == expected.z,
            "Compute pairsScalar matches single-table reference bit-for-bit");

    // Verify Lorentz-Berthelot cross-species pair (0: σ=2,ε=1; 1: σ=3,ε=4 -> σ_01=2.5, ε_01=2.0, r_c=6.25).
    const auto mixSnap = ljForce.mixTable().buffer().part(0).source().latest();
    REQUIRE(mixSnap.has_value());
    const auto mixLease = mixSnap->read();
    const auto mixBytes = Transfer::Cpu::map(mixLease);
    Data::Cpu::Tensor<const ForceFields::LjPair, 2> mixView{mixBytes.data(), mixBytes.size(),
                                                            ljForce.mixTable().dims()};
    const auto cross = mixView(0, 1);
    REQUIRE((std::fabs(cross.sigma2 - 6.25f) < 1e-6f && std::fabs(cross.eps24 - 48.0f) < 1e-5f &&
             std::fabs(cross.cutoff2 - 39.0625f) < 1e-4f),
            "Lorentz-Berthelot mixing table stores exact cross-species constants");

    box.buffer().close();
    elements.close();
    atoms.close();
}

TEST(ForceFields_compute_wgpu_parity_and_hybrid, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 1, 1};

    std::shared_ptr<Wgpu::Instance> gpuInstance;
    std::unique_ptr<Machine::GpuDevice> gpu;
    try {
        gpuInstance = std::make_shared<Wgpu::Instance>();
        gpu = std::make_unique<Machine::GpuDevice>(gpuInstance, Transfer::DomainId{2}, events);
    } catch (const std::exception& error) { SKIP(error.what()); }

    const uint64_t gpuErrorsBefore = Wgpu::errorCount();
    {
        Compute::Runtime rt;
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
        ForceFields::Cpu::registerKernels(rt);
        ForceFields::Wgpu::registerKernels(rt);

        const Geometry::Space space{glm::vec3(0.0f), glm::vec3(12.5f), glm::bvec3(true, false, false)};

        PosRows pos;
        for (size_t row = 0; row < 100; ++row) {
            pos.x.push_back(2.5f * float(row % 5) + 0.1f * std::sin(float(row)));
            pos.y.push_back(2.5f * float(row / 5 % 5) + 0.1f * std::cos(float(row)));
            pos.z.push_back(2.5f * float(row / 25));
            pos.ids.push_back(uint32_t(row % 2));
        }

        Data::Table atoms{{.parts = 2, .capacity = 64}};
        atoms.add<Pos>({.buffers = 4});
        atoms.add<DataId>({.buffers = 4});
        atoms.add<Force>({.buffers = 4});
        uploadPositions(atoms, cpu.memory(), {60, 40}, pos);

        Data::Table elements{{.parts = 1, .capacity = 16}};
        elements.add<ElementLj>({.buffers = 2});
        const std::array<std::pair<float, float>, 2> species{{{2.0f, 1.0f}, {2.6f, 0.5f}}};
        uploadElements(elements, cpu.memory(), species);

        Data::Uniform<Boundaries::SpaceBox> box{Boundaries::SpaceBox::from(space)};
        ForceFields::LennardJonesForce ljForce{2.5f};
        auto ljFn = ljForce.function();

        Compute::CompileOptions refOpts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};
        auto ref = rt.compile("pairs/ref", ljFn, refOpts, atoms, elements, box);
        ref();
        const ForceRows expected = downloadForces(atoms, rt);
        ref.close();
        REQUIRE(anyNonZero(expected), "pairs pushed");

        // Full GPU pass tests both MixLj.wgsl and multi-species Pairs.wgsl end-to-end against CPU.
        Compute::CompileOptions gpuOpts{.defaultDevice = "gpu0", .defaultVariant = "wgpu"};
        auto gpuRun = rt.compile("pairs/gpu", ljFn, gpuOpts, atoms, elements, box);
        gpuRun();
        const ForceRows gpuActual = downloadForces(atoms, rt);
        gpuRun.close();
        REQUIRE(closeEnough(gpuActual, expected, 1e-3f, 1e-4f), "MixLj + LennardJones WGPU matches CPU");

        const Compute::ParityOptions parityOpts{.absTol = 1e-3f, .relTol = 1e-4f};
        const auto report = Compute::verifyBackendParity(rt, Compute::fn<ForceFields::LennardJones>("lj"), atoms,
                                                         parityOpts, box, ljForce.mixTable());
        REQUIRE((!report.entries.empty() && report.allPassed()), "LennardJones CPU/WGPU parity");

        Compute::CompileOptions hybridOpts;
        hybridOpts.deviceByOp = {{"mix_lj", "cpu0"}, {"lj#0", "cpu0"}, {"lj#1", "gpu0"}};
        hybridOpts.variantByOp = {{"mix_lj", "scalar"}, {"lj#0", "scalar"}, {"lj#1", "wgpu"}};
        auto hybrid = rt.compile("pairs/hybrid", ljFn, hybridOpts, atoms, elements, box);
        hybrid();
        const ForceRows actual = downloadForces(atoms, rt);
        REQUIRE(hybrid.crossDomainCopies() > 0, "hybrid All<Pos>/LjMixTable triggers cross-domain copy");
        hybrid.close();

        REQUIRE(closeEnough(actual, expected, 1e-3f, 1e-4f), "hybrid CPU+GPU matches pure CPU reference");

        box.buffer().close();
        elements.close();
        atoms.close();
        rt.removeDevice("gpu0");
    }
    REQUIRE(Wgpu::errorCount() == gpuErrorsBefore, "no WGPU validation errors");
}

TEST(ForceFields_compute_sum_force_accumulates_with_wall_force, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 1, 1};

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
        Boundaries::Cpu::registerKernels(rt);
        Boundaries::Wgpu::registerKernels(rt);
        ForceFields::Cpu::registerKernels(rt);
        ForceFields::Wgpu::registerKernels(rt);

        Boundaries::Domain domain{Geometry::Shape::sphere(10.0f)};
        Boundaries::WallLaws laws{domain};
        REQUIRE(laws.setLaw("soft").has_value());
        laws.setStiffness(10.0f);
        laws.setRange(5.0f);
        laws.setExponent(2.0f);

        Data::Table elements{{.parts = 1, .capacity = 16}};
        elements.add<ElementLj>({.buffers = 2});
        const std::array<std::pair<float, float>, 1> species{{{2.0f, 1.0f}}};
        uploadElements(elements, cpu.memory(), species);
        ForceFields::LennardJonesForce ljForce{2.5f};

        PosRows pos;
        for (size_t i = 0; i < 16; ++i) {
            const float a = float(i) * 0.15f;
            pos.x.push_back(8.5f * std::cos(a));
            pos.y.push_back(8.5f * std::sin(a));
            pos.z.push_back(0.5f * std::sin(float(i)));
        }

        Data::Table atoms{{.parts = 2, .capacity = 64}};
        atoms.add<Pos>({.buffers = 4});
        atoms.add<DataId>({.buffers = 4});
        atoms.add<Force>({.buffers = 4});
        uploadPositions(atoms, cpu.memory(), {8, 8}, pos);

        auto walls = Compute::fn<Boundaries::WallForce>("walls");
        auto pairs = ljForce.function();
        Compute::Function total("total_forces");
        total.add(walls);
        total.add(pairs);

        const auto runCheck = [&](const std::string& dev, const std::string& var, float absTol, float relTol) {
            const Compute::CompileOptions opts{.defaultDevice = dev, .defaultVariant = var};
            auto cWall = rt.compile("sum/wall", walls, opts, atoms, domain.code(), laws.materials());
            cWall();
            const ForceRows fWall = downloadForces(atoms, rt);
            cWall.close();

            auto cPairs = rt.compile("sum/pairs", pairs, opts, atoms, elements, domain.spaceBox());
            cPairs();
            const ForceRows fPairs = downloadForces(atoms, rt);
            cPairs.close();

            auto cTotal = rt.compile("sum/total", total, opts, atoms, elements, domain.code(), laws.materials(),
                                     domain.spaceBox());
            cTotal();
            const ForceRows fTotal = downloadForces(atoms, rt);
            cTotal.close();

            ForceRows expected;
            expected.x.resize(fWall.x.size());
            expected.y.resize(fWall.y.size());
            expected.z.resize(fWall.z.size());
            for (size_t i = 0; i < fWall.x.size(); ++i) {
                expected.x[i] = fWall.x[i] + fPairs.x[i];
                expected.y[i] = fWall.y[i] + fPairs.y[i];
                expected.z[i] = fWall.z[i] + fPairs.z[i];
            }
            REQUIRE(anyNonZero(fWall), "wall forces non-zero");
            REQUIRE(anyNonZero(fPairs), "pair forces non-zero");
            REQUIRE(closeEnough(fTotal, expected, absTol, relTol), "WallForce + Pairs accumulate via Sum<Force>");
        };

        runCheck("cpu0", "scalar", 1e-5f, 1e-5f);
        if (hasGpu) runCheck("gpu0", "wgpu", 1e-3f, 1e-4f);

        elements.close();
        atoms.close();
        if (hasGpu) rt.removeDevice("gpu0");
    }
    if (hasGpu) REQUIRE(Wgpu::errorCount() == gpuErrorsBefore, "no WGPU validation errors");
}
