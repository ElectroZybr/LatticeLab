#include <lattice-test/Tests.hpp>

#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include <boundaries-cpu/Walls.hpp>
#include <boundaries-cpu/Wrap.hpp>
#include <boundaries-wgpu/Walls.hpp>
#include <boundaries-wgpu/Wrap.hpp>
#include <boundaries/Domain.hpp>
#include <boundaries/WallLaws.hpp>
#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <compute/Parity.hpp>
#include <compute/Runtime.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <data/Uniform.hpp>
#include <geometry/Shape.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Pool.hpp>
#include <tasks/Team.hpp>

namespace {

struct ParticleRows { std::vector<float> x, y, z, vx, vy, vz, fx, fy, fz; };

ParticleRows seedRows(size_t n) {
    ParticleRows rows;
    rows.x.resize(n), rows.y.resize(n), rows.z.resize(n);
    rows.vx.resize(n), rows.vy.resize(n), rows.vz.resize(n);
    rows.fx.resize(n), rows.fy.resize(n), rows.fz.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const float t = float(i) * 0.37f;
        rows.x[i] = 1.7f * std::cos(t) + (i % 5 == 0 ? 2.6f : 0.0f);
        rows.y[i] = 1.6f * std::sin(t);
        rows.z[i] = 0.2f * std::sin(3.0f * t);
        rows.vx[i] = std::sin(t), rows.vy[i] = std::cos(t), rows.vz[i] = 0.5f;
        rows.fx[i] = 0.0f, rows.fy[i] = 0.0f, rows.fz[i] = 0.0f;
    }
    return rows;
}

void uploadRows(Data::Table& atoms, Transfer::DomainAPI& host, const ParticleRows& rows) {
    const size_t parts = atoms.count();
    const size_t perPart = rows.x.size() / parts;
    for (size_t p = 0; p < parts; ++p) {
        atoms.setRows(p, perPart);
        const size_t off = p * perPart;
        auto put = [&]<class Tag>(const std::vector<float>& a, const std::vector<float>& b,
                                  const std::vector<float>& c) {
            auto w = atoms.field<Tag>(p).write(host);
            auto v = Data::Cpu::write<Tag>(*w, perPart);
            for (size_t i = 0; i < perPart; ++i) {
                v.column(0)[i] = a[off + i];
                v.column(1)[i] = b[off + i];
                v.column(2)[i] = c[off + i];
            }
            atoms.field<Tag>(p).publish(std::move(*w));
        };
        put.operator()<Pos>(rows.x, rows.y, rows.z);
        put.operator()<Vel>(rows.vx, rows.vy, rows.vz);
        put.operator()<Force>(rows.fx, rows.fy, rows.fz);
    }
}

ParticleRows downloadRows(Data::Table& atoms) {
    ParticleRows out;
    for (size_t p = 0; p < atoms.count(); ++p) {
        const size_t n = atoms.rows(p);
        auto get = [&]<class Tag>(std::vector<float>& a, std::vector<float>& b, std::vector<float>& c) {
            const auto snap = atoms.field<Tag>(p).source().latest();
            REQUIRE(snap.has_value(), "field initialized");
            const auto v = Data::Cpu::read<Tag>(snap->read(), n);
            for (size_t i = 0; i < n; ++i) {
                a.push_back(v.column(0)[i]);
                b.push_back(v.column(1)[i]);
                c.push_back(v.column(2)[i]);
            }
        };
        get.operator()<Pos>(out.x, out.y, out.z);
        get.operator()<Vel>(out.vx, out.vy, out.vz);
        get.operator()<Force>(out.fx, out.fy, out.fz);
    }
    return out;
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) return false;
    return true;
}

auto wrapFn(std::string name = "wrap") {
    auto fn = Compute::fn<Boundaries::Wrap>(std::move(name));
    fn.impl("scalar", Boundaries::Cpu::wrapScalar);
    fn.impl("wgpu", Boundaries::Wgpu::wrap, &Boundaries::Wgpu::kWrapShader);
    return fn;
}

auto wallConstraintFn(std::string name = "walls") {
    auto fn = Compute::fn<Boundaries::WallConstraint>(std::move(name));
    fn.impl("scalar", Boundaries::Cpu::wallConstraintScalar);
    fn.impl("wgpu", Boundaries::Wgpu::wallConstraint, &Boundaries::Wgpu::kWallConstraintShader);
    return fn;
}

auto wallForceFn(std::string name = "soft") {
    auto fn = Compute::fn<Boundaries::WallForce>(std::move(name));
    fn.impl("scalar", Boundaries::Cpu::wallForceScalar);
    fn.impl("wgpu", Boundaries::Wgpu::wallForce, &Boundaries::Wgpu::kWallForceShader);
    return fn;
}

} // namespace

TEST(Boundaries_computeMatchesDirectCpu, Lattice::Fixture) {
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 1, 1};
    Compute::Runtime rt;
    Compute::Cpu::addDevice(rt, "cpu0", cpu, team);

    Boundaries::Domain domain{Geometry::Shape::sphere(1.5f).periodic({4.0f, 0.0f, 0.0f})};
    Boundaries::WallLaws laws{domain};
    Data::Array<Geometry::Instruction> code{1};
    Data::Array<Boundaries::Material> materials{1};
    Data::Uniform<Boundaries::SpaceBox> spaceBox{Boundaries::SpaceBox::from(domain.space())};
    Data::Table atoms{{.parts = 2, .capacity = 64}};
    atoms.add<Pos>({.buffers = 2});
    atoms.add<Vel>({.buffers = 2});
    atoms.add<Force>({.buffers = 2});
    const ParticleRows initial = seedRows(20);
    const Compute::CompileOptions opts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};

    // Wrap
    {
        uploadRows(atoms, cpu.memory(), initial);
        auto c = rt.compile("wrap", wrapFn(), opts, atoms, spaceBox);
        c();
        c.close();
        const auto got = downloadRows(atoms);
        auto exp = initial;
        Boundaries::Cpu::wrapPositions(domain.space(), exp.x, exp.y, exp.z);
        REQUIRE((sameBits(got.x, exp.x) && sameBits(got.y, exp.y) && sameBits(got.z, exp.z)),
                "wrap matches bit-for-bit");
    }
    // Hard walls
    {
        REQUIRE(laws.setLaw("hard").has_value());
        laws.restitution = 0.5f;
        REQUIRE(laws.sync(code, materials, rt));
        uploadRows(atoms, cpu.memory(), initial);
        auto c = rt.compile("hard", wallConstraintFn("hard"), opts, atoms, code, materials);
        c();
        c.close();
        const auto got = downloadRows(atoms);
        auto exp = initial;
        Boundaries::Cpu::Walls walls{domain.geometry(), {laws.material()}};
        walls.constrain({exp.x, exp.y, exp.z, exp.vx, exp.vy, exp.vz});
        REQUIRE((sameBits(got.x, exp.x) && sameBits(got.y, exp.y) && sameBits(got.z, exp.z) &&
                 sameBits(got.vx, exp.vx) && sameBits(got.vy, exp.vy) && sameBits(got.vz, exp.vz)),
                "hard walls match bit-for-bit");
    }
    // Soft walls (Sum<Force> zeroes Force before adding)
    {
        REQUIRE(laws.setLaw("soft").has_value());
        laws.stiffness = 10.0f;
        laws.range = 0.5f;
        laws.exponent = 2.0f;
        REQUIRE(laws.sync(code, materials, rt));
        uploadRows(atoms, cpu.memory(), initial);
        auto c = rt.compile("soft", wallForceFn(), opts, atoms, code, materials);
        c();
        c.close();
        const auto got = downloadRows(atoms);
        auto exp = initial;
        Boundaries::Cpu::Walls walls{domain.geometry(), {laws.material()}};
        walls.addForces(exp.x, exp.y, exp.z, exp.fx, exp.fy, exp.fz);
        REQUIRE((sameBits(got.fx, exp.fx) && sameBits(got.fy, exp.fy) && sameBits(got.fz, exp.fz)),
                "soft walls match bit-for-bit");
    }

    code.close();
    materials.close();
    spaceBox.buffer().close();
    atoms.close();
}

TEST(Boundaries_backendParityAndHybrid, Lattice::Fixture) {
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
        Boundaries::Domain domain{Geometry::Shape::sphere(1.5f).periodic({4.0f, 0.0f, 0.0f})};
        Boundaries::WallLaws laws{domain};
        Data::Array<Geometry::Instruction> code{1};
        Data::Array<Boundaries::Material> materials{1};
        Data::Uniform<Boundaries::SpaceBox> spaceBox{Boundaries::SpaceBox::from(domain.space())};

        Data::Table atoms{{.parts = 4, .capacity = 256}};
        atoms.add<Pos>({.buffers = 3});
        atoms.add<Vel>({.buffers = 3});
        atoms.add<Force>({.buffers = 2});
        uploadRows(atoms, cpu.memory(), seedRows(800));

        const Compute::ParityOptions parityOpts{.absTol = 1e-4f, .relTol = 1e-4f};

        if (hasGpu) {
            const auto wrapReport = Compute::verifyBackendParity(rt, wrapFn(), atoms, parityOpts, spaceBox);
            REQUIRE((!wrapReport.entries.empty() && wrapReport.allPassed()), "Wrap parity");

            REQUIRE(laws.setLaw("hard").has_value());
            laws.restitution = 0.5f;
            REQUIRE(laws.sync(code, materials, rt));
            const auto hardReport =
                Compute::verifyBackendParity(rt, wallConstraintFn("hard"), atoms, parityOpts, code, materials);
            REQUIRE((!hardReport.entries.empty() && hardReport.allPassed()), "WallConstraint parity");

            REQUIRE(laws.setLaw("soft").has_value());
            laws.stiffness = 10.0f;
            laws.range = 0.5f;
            laws.exponent = 2.0f;
            REQUIRE(laws.sync(code, materials, rt));
            const auto softReport = Compute::verifyBackendParity(rt, wallForceFn(), atoms, parityOpts, code, materials);
            REQUIRE((!softReport.entries.empty() && softReport.allPassed()), "WallForce parity");

            // Живое обновление формы и закона (включая `relayout` на `Data::Array`) без пересоздания пайплайнов.
            domain.setShape(Geometry::Shape::box({2.0f, 2.0f, 2.0f}), "cube(4)");
            REQUIRE(laws.setLaw("hard").has_value());
            REQUIRE(laws.sync(code, materials, rt));
            REQUIRE(!laws.sync(code, materials, rt));
            spaceBox.set(Boundaries::SpaceBox::from(domain.space()));
            const auto liveReport =
                Compute::verifyBackendParity(rt, wallConstraintFn("hard"), atoms, parityOpts, code, materials);
            REQUIRE((!liveReport.entries.empty() && liveReport.allPassed()), "live updated shape parity");

            // Гибридный прогон: wrap на cpu0 → WallConstraint на gpu0.
            Compute::Flow flow("wrap_and_walls");
            flow.add(wrapFn());
            flow.add(wallConstraintFn("walls"));

            domain.setShape(Geometry::Shape::sphere(1.5f).periodic({4.0f, 0.0f, 0.0f}));
            spaceBox.set(Boundaries::SpaceBox::from(domain.space()));
            laws.sync(code, materials, rt);

            const auto saved = Compute::Detail::readFloatSnapshot(atoms, rt);
            Compute::CompileOptions refOpts{.defaultDevice = "cpu0", .defaultVariant = "scalar"};
            auto ref = rt.compile("hybrid/ref", flow, refOpts, atoms, spaceBox, code, materials);
            ref();
            REQUIRE((ref.inPlaceReuses() > 0 && ref.cowFallbacks() == 0), "CPU flow runs in-place");
            ref.close();
            const auto expected = Compute::Detail::readFloatSnapshot(atoms, rt);

            Compute::Detail::restoreFloatSnapshot(atoms, saved, rt);
            Compute::CompileOptions hybridOpts;
            hybridOpts.deviceByOp = {{"wrap", "cpu0"}, {"walls", "gpu0"}};
            hybridOpts.variantByOp = {{"wrap", "scalar"}, {"walls", "wgpu"}};
            auto hybrid = rt.compile("hybrid/run", flow, hybridOpts, atoms, spaceBox, code, materials);
            hybrid();
            REQUIRE(hybrid.crossDomainCopies() > 0, "automatic cross-domain copy inserted");
            hybrid.close();
            const auto actual = Compute::Detail::readFloatSnapshot(atoms, rt);
            REQUIRE(actual.size() == expected.size());
            for (size_t s = 0; s < actual.size(); ++s) {
                REQUIRE(actual[s].size() == expected[s].size());
                for (size_t i = 0; i < actual[s].size(); ++i)
                    REQUIRE(std::abs(actual[s][i] - expected[s][i]) <= 1e-4f + 1e-4f * std::abs(expected[s][i]),
                            "hybrid Wrap -> WallConstraint matches CPU");
            }
        }

        code.close();
        materials.close();
        spaceBox.buffer().close();
        atoms.close();
    }
    if (hasGpu) {
        REQUIRE(Wgpu::errorCount() == gpuErrorsBefore, "no WGPU validation errors");
        rt.removeDevice("gpu0");
    }
}
