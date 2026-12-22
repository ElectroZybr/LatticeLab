#include <lattice-test/Tests.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include <boundaries-cpu/Walls.hpp>
#include <boundaries-wgpu/Walls.hpp>
#include <boundaries/Domain.hpp>
#include <boundaries/WallLaws.hpp>
#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <compute/Parity.hpp>
#include <compute/Runtime.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <data/Uniform.hpp>
#include <forcefields-cpu/Pairs.hpp>
#include <forcefields-wgpu/Pairs.hpp>
#include <geometry/Shape.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Pool.hpp>
#include <tasks/Team.hpp>

namespace {

struct PosRows { std::vector<float> x, y, z; };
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

auto wallForceFn(std::string name = "walls") {
    auto fn = Compute::fn<Boundaries::WallForce>(std::move(name));
    fn.impl("scalar", Boundaries::Cpu::wallForceScalar);
    fn.impl("wgpu", Boundaries::Wgpu::wallForce, &Boundaries::Wgpu::kWallForceShader);
    return fn;
}

} // namespace

TEST(ForceFields_compute_cpu_matches_reference_across_parts, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 1, 1};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
    ForceFields::Cpu::registerPairs(rt);

    const Geometry::Space space{glm::vec3(-1.0f), glm::vec3(2.0f), glm::bvec3(true, false, false)};
    const ForceFields::LennardJones lj{.epsilon = 1.0f, .sigma = 0.2f, .cutoff = 0.5f};

    PosRows pos;
    for (size_t i = 0; i < 10; ++i) {
        const float t = float(i) * 1.3f;
        pos.x.push_back(i == 0 ? -0.95f : (i == 9 ? 0.95f : 0.4f * std::cos(t)));
        pos.y.push_back(0.4f * std::sin(t));
        pos.z.push_back(0.05f * float(i));
    }

    Data::Table atoms{{.parts = 2, .capacity = 64}};
    atoms.add<Pos>({.buffers = 2});
    atoms.add<Force>({.buffers = 2});
    uploadPositions(atoms, cpu.memory(), {6, 4}, pos);

    Data::Uniform<Boundaries::SpaceBox> box{Boundaries::SpaceBox::from(space)};
    Data::Uniform<ForceFields::LennardJones> potential{lj};

    auto fn = Compute::fn<ForceFields::Pairs>("pairs");
    Compute::CompileOptions opts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};
    auto compiled = rt.compile("pairs/cpu", fn, opts, atoms, box, potential);
    compiled();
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

    box.buffer().close();
    potential.buffer().close();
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
        ForceFields::Cpu::registerPairs(rt);
        ForceFields::Wgpu::registerPairs(rt);

        const Geometry::Space space{glm::vec3(0.0f), glm::vec3(1.25f), glm::bvec3(true, false, false)};
        const ForceFields::LennardJones lj{.epsilon = 1.0f, .sigma = 0.2f, .cutoff = 0.5f};

        PosRows pos;
        for (size_t row = 0; row < 100; ++row) {
            pos.x.push_back(0.25f * float(row % 5) + 0.01f * std::sin(float(row)));
            pos.y.push_back(0.25f * float(row / 5 % 5) + 0.01f * std::cos(float(row)));
            pos.z.push_back(0.25f * float(row / 25));
        }

        Data::Table atoms{{.parts = 2, .capacity = 64}};
        atoms.add<Pos>({.buffers = 4});
        atoms.add<Force>({.buffers = 4});
        uploadPositions(atoms, cpu.memory(), {60, 40}, pos);

        Data::Uniform<Boundaries::SpaceBox> box{Boundaries::SpaceBox::from(space)};
        Data::Uniform<ForceFields::LennardJones> potential{lj};
        auto fn = Compute::fn<ForceFields::Pairs>("pairs");

        const Compute::ParityOptions parityOpts{.absTol = 1e-3f, .relTol = 1e-4f};
        const auto report = Compute::verifyBackendParity(rt, fn, atoms, parityOpts, box, potential);
        REQUIRE((!report.entries.empty() && report.allPassed()), "Pairs CPU/WGPU parity");

        Compute::CompileOptions refOpts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};
        auto ref = rt.compile("pairs/ref", fn, refOpts, atoms, box, potential);
        ref();
        const ForceRows expected = downloadForces(atoms, rt);
        ref.close();
        REQUIRE(anyNonZero(expected), "pairs pushed");

        Compute::CompileOptions hybridOpts;
        hybridOpts.deviceByOp = {{"pairs#0", "cpu0"}, {"pairs#1", "gpu0"}};
        hybridOpts.variantByOp = {{"pairs#0", "scalar"}, {"pairs#1", "wgpu"}};
        auto hybrid = rt.compile("pairs/hybrid", fn, hybridOpts, atoms, box, potential);
        hybrid();
        const ForceRows actual = downloadForces(atoms, rt);
        REQUIRE(hybrid.crossDomainCopies() > 0, "hybrid All<Pos> triggers cross-domain copy");
        hybrid.close();

        REQUIRE(closeEnough(actual, expected, 1e-3f, 1e-4f), "hybrid CPU+GPU matches pure CPU reference");

        box.buffer().close();
        potential.buffer().close();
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
        ForceFields::Cpu::registerPairs(rt);
        if (hasGpu) {
            Compute::Wgpu::addDevice(rt, "gpu0", *gpu);
            ForceFields::Wgpu::registerPairs(rt);
        }

        Boundaries::Domain domain{Geometry::Shape::sphere(1.0f)};
        Boundaries::WallLaws laws{domain};
        REQUIRE(laws.setLaw("soft").has_value());
        laws.stiffness = 10.0f;
        laws.range = 0.5f;
        laws.exponent = 2.0f;
        Data::Array<Geometry::Instruction> code{1};
        Data::Array<Boundaries::Material> materials{1};
        REQUIRE(laws.sync(code, materials, rt));

        const ForceFields::LennardJones lj{.epsilon = 1.0f, .sigma = 0.2f, .cutoff = 0.5f};
        Data::Uniform<Boundaries::SpaceBox> box{Boundaries::SpaceBox::from(domain.space())};
        Data::Uniform<ForceFields::LennardJones> potential{lj};

        // Частицы близко к стенке сферы (r ≈ 0.85 при range = 0.5) и друг к другу (< cutoff = 0.5).
        PosRows pos;
        for (size_t i = 0; i < 16; ++i) {
            const float a = float(i) * 0.15f;
            pos.x.push_back(0.85f * std::cos(a));
            pos.y.push_back(0.85f * std::sin(a));
            pos.z.push_back(0.05f * std::sin(float(i)));
        }

        Data::Table atoms{{.parts = 2, .capacity = 64}};
        atoms.add<Pos>({.buffers = 4});
        atoms.add<Force>({.buffers = 4});
        uploadPositions(atoms, cpu.memory(), {8, 8}, pos);

        auto walls = wallForceFn("walls");
        auto pairs = Compute::fn<ForceFields::Pairs>("pairs");
        Compute::Flow flow("total_forces");
        flow.add(walls);
        flow.add(pairs);

        const auto runCheck = [&](const std::string& dev, const std::string& var, float absTol, float relTol) {
            const Compute::CompileOptions opts{.defaultDevice = dev, .defaultVariant = var};
            auto cWall = rt.compile("sum/wall", walls, opts, atoms, code, materials);
            cWall();
            const ForceRows fWall = downloadForces(atoms, rt);
            cWall.close();

            auto cPairs = rt.compile("sum/pairs", pairs, opts, atoms, box, potential);
            cPairs();
            const ForceRows fPairs = downloadForces(atoms, rt);
            cPairs.close();

            auto cFlow = rt.compile("sum/flow", flow, opts, atoms, code, materials, box, potential);
            cFlow();
            const ForceRows fTotal = downloadForces(atoms, rt);
            cFlow.close();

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

        code.close();
        materials.close();
        box.buffer().close();
        potential.buffer().close();
        atoms.close();
        if (hasGpu) rt.removeDevice("gpu0");
    }
    if (hasGpu) REQUIRE(Wgpu::errorCount() == gpuErrorsBefore, "no WGPU validation errors");
}
