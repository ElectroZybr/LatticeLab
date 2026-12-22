// Hot paths of the boundaries library: run `xmake run Boundaries.bench [name or group]`.
// Walls: implementations of one work side by side — cpu (one thread and all of them, the
// Tasks::Workers axis) and gpu (Compute::Wgpu over Data::Array) — each checked against cpu
// before it is measured, split into phases (BmRunner Trace). A group run prints the crossovers N*.
#include <algorithm>
#include <cmath>
#include <memory>
#include <random>
#include <vector>

#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <boundaries/Domain.hpp>
#include <boundaries/WallLaws.hpp>
#include <boundaries-cpu/Walls.hpp>
#include <boundaries-cpu/Wrap.hpp>
#include <boundaries-wgpu/Walls.hpp>
#include <data/Array.hpp>
#include <compute/Runtime.hpp>
#include <compute-cpu/Executor.hpp>
#include <compute-wgpu/Executor.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Table.hpp>
#include <geometry/Field.hpp>
#include <geometry/Space.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>
#include <transfer-wgpu/Storage.hpp>

using namespace Boundaries;
using namespace Boundaries::Cpu;
using namespace Geometry;
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;

namespace {

// clang-format off
struct PX { using type = float; };
struct PY { using type = float; };
struct PZ { using type = float; };
struct VX { using type = float; };
struct VY { using type = float; };
struct VZ { using type = float; };
struct FX { using type = float; };
struct FY { using type = float; };
struct FZ { using type = float; };
// clang-format on

/// Particle columns as a simulation keeps them: the nine columns in one block.
struct Particles {
    explicit Particles(size_t n = 0) : rows(n), data(9 * n, 0.0f) {}
    template<class Tag>
    std::span<float> span() {
        return std::span(data).subspan(index<Tag>() * rows, rows);
    }
    template<class Tag>
    std::span<const float> span() const {
        return std::span(data).subspan(index<Tag>() * rows, rows);
    }
    std::span<const float> column(size_t c) const { return std::span(data).subspan(c * rows, rows); }
    size_t size() const noexcept { return rows; }
    template<class Tag>
    static constexpr size_t index() {
        return []<class... C>(std::tuple<C...>*) {
            size_t i = 0, f = 0;
            ((std::is_same_v<Tag, C> ? (f = i, ++i) : ++i), ...);
            return f;
        }(static_cast<std::tuple<PX, PY, PZ, VX, VY, VZ, FX, FY, FZ>*>(nullptr));
    }
    size_t rows;
    std::vector<float> data;
};

/// Rows [begin, end) of the particles for the walls.
Walls::Columns rows(Particles& t, size_t begin, size_t end) {
    const auto cut = [&](std::span<float> column) { return column.subspan(begin, end - begin); };
    return {cut(t.span<PX>()), cut(t.span<PY>()), cut(t.span<PZ>()),
            cut(t.span<VX>()), cut(t.span<VY>()), cut(t.span<VZ>())};
}

/// Particle table, plus its initial state for prepare().
struct Table {
    explicit Table(size_t n) : table(n), initial(n) {}
    explicit Table(const Particles& from) : table(from), initial(from) {}
    /// Restore the initial state (one block copy).
    void reset() { std::ranges::copy(initial.data, table.data.begin()); }
    Particles table, initial;
};

const std::vector<size_t> Sizes = {1'000, 10'000, 100'000, 1'000'000};

/// Points spread over a box larger than the space: wraps and walls both happen.
struct Points : Lattice::Fixture {
    explicit Points(size_t n) : x(n), y(n), z(n), out(n) {
        std::mt19937 random(1);
        std::uniform_real_distribution<float> coordinate(-15, 25);
        for (size_t i = 0; i < n; ++i)
            sx.push_back(coordinate(random)), sy.push_back(coordinate(random)), sz.push_back(coordinate(random));
    }
    void prepare() override { x = sx, y = sy, z = sz; }

    std::vector<float> x, y, z, out;
    std::vector<float> sx, sy, sz;
};

/// A test tube with a mixer: capsule region minus a blended paddle, rounded.
Shape tube() {
    auto vessel = Shape::capsule({5, 1, 5}, {5, 9, 5}, 4);
    auto shaft = Shape::capsule({5, 3, 5}, {5, 10, 5}, 0.3f);
    auto paddle = std::move(Shape::box({2, 0.3f, 0.2f})).translated({5, 3, 5});
    return std::move(vessel) - std::move(Shape::smoothUnion(std::move(shaft), std::move(paddle), 0.2f)).rounded(0.05f);
}

} // namespace

BENCH_GROUP(Space) { bench.config.sizes = Sizes; }

namespace {
/// Positions spread over three periods of the box.
struct WrapTable : Lattice::Fixture, Table {
    explicit WrapTable(size_t n) : Table(n) {
        std::mt19937 random(1);
        std::uniform_real_distribution<float> coordinate(-15, 25);
        auto x = initial.span<PX>(), y = initial.span<PY>(), z = initial.span<PZ>();
        for (size_t i = 0; i < n; ++i) x[i] = coordinate(random), y[i] = coordinate(random), z[i] = coordinate(random);
    }
    void prepare() override { reset(); }
};
} // namespace

BENCH_GROUPED(Space, WrapColumns, WrapTable, "wrap positions of a SoA, three periodic axes") {
    const Space space{{0, 0, 0}, {10, 10, 10}, {true, true, true}};
    bench.measure<WrapTable>(
        [&](WrapTable& t) { wrapPositions(space, t.table.span<PX>(), t.table.span<PY>(), t.table.span<PZ>()); });
}

BENCH_GROUPED(Space, MinimumImage, Points, "minimum image of consecutive separations") {
    const Space space{{0, 0, 0}, {10, 10, 10}, {true, true, true}};
    bench.measure<Points>([&](Points& points) {
        float sum = 0;
        for (size_t i = 1; i < points.x.size(); ++i)
            sum += space
                       .minimumImage({points.x[i] - points.x[i - 1], points.y[i] - points.y[i - 1],
                                      points.z[i] - points.z[i - 1]})
                       .x;
        return sum;
    });
}

BENCH_GROUP(Geometry) { bench.config.sizes = Sizes; }

BENCH_GROUPED(Geometry, EvaluateBlocks, Points, "tube with a mixer, SoA in blocks of 64") {
    const Field geometry{tube()};
    bench.measure<Points>([&](Points& points) { geometry.evaluate(points.x, points.y, points.z, points.out); });
}

BENCH_GROUPED(Geometry, SamplePoints, Points, "same program, one point at a time") {
    const Field geometry{tube()};
    bench.measure<Points>([&](Points& points) {
        float sum = 0;
        for (size_t i = 0; i < points.x.size(); ++i) sum += geometry.distance({points.x[i], points.y[i], points.z[i]});
        return sum;
    });
}

BENCH_GROUPED(Geometry, Normals, Points, "normal per point (four evaluations)") {
    const Field geometry{tube()};
    bench.measure<Points>([&](Points& points) {
        float sum = 0;
        for (size_t i = 0; i < points.x.size(); ++i) sum += geometry.normal({points.x[i], points.y[i], points.z[i]}).x;
        return sum;
    });
}

namespace {

/// The particles of the Walls works before a step: inside and around the tube, most in
/// the region, some in the walls. Also the result of a step, to check an implementation.
struct TubeInput { Particles table; };

TubeInput tubeInput(size_t n) {
    TubeInput input{Particles(n)};
    std::mt19937 random(2);
    std::uniform_real_distribution<float> radial(0, 4.4f), angle(0, 6.2831853f), height(0, 10), speed(-1, 1);
    auto x = input.table.span<PX>(), y = input.table.span<PY>(), z = input.table.span<PZ>();
    auto vx = input.table.span<VX>(), vy = input.table.span<VY>(), vz = input.table.span<VZ>();
    for (size_t i = 0; i < n; ++i) {
        const float r = radial(random), a = angle(random);
        x[i] = 5 + r * std::cos(a), y[i] = height(random), z[i] = 5 + r * std::sin(a);
        vx[i] = speed(random), vy[i] = speed(random), vz[i] = speed(random);
    }
    return input;
}

/// Every column within 1e-3 of its largest value: the GPU rounds differently.
bool near(const TubeInput& expected, const TubeInput& actual) {
    const auto& a = expected.table;
    const auto& b = actual.table;
    if (a.size() != b.size()) return false;
    for (size_t column = 0; column < 9; ++column) {
        const auto x = a.column(column), y = b.column(column);
        float largest = 1e-6f, worst = 0;
        for (size_t i = 0; i < x.size(); ++i)
            largest = std::max(largest, std::abs(x[i])), worst = std::max(worst, std::abs(x[i] - y[i]));
        if (worst / largest > 1e-3f) return false;
    }
    return true;
}

struct TubeParticles : Lattice::Fixture, Table {
    using Input = TubeInput;
    explicit TubeParticles(const TubeInput& input) : Table(input.table) {}
    void prepare() override { reset(); }
    TubeInput state() const { return {table}; }
};

/// Tube particles executed through `Compute::Wgpu` over `Data::Array`.
template<bool IsForce>
struct GpuTubeFixture : TubeParticles {
    static constexpr bool Reuse = true;
    explicit GpuTubeFixture(const TubeInput& input)
        : TubeParticles(input), events(std::make_shared<Machine::Events>()),
          cpu({}, Transfer::DomainId{1}, events, true), team(Tasks::benchPool()),
          gpuInstance(std::make_shared<::Wgpu::Instance>()), gpu(gpuInstance, Transfer::DomainId{2}, events),
          atoms({.parts = 1, .capacity = std::max<size_t>(input.table.size(), 1)}), domain(tube()), laws(domain) {
        Compute::Cpu::addDevice(rt, "cpu0", cpu, team);
        Compute::Wgpu::addDevice(rt, "gpu0", gpu);
        if constexpr (IsForce) {
            (void)laws.setLaw("soft");
            laws.stiffness = 10.0f;
            laws.range = 0.5f;
            laws.exponent = 6.0f;
        }
        laws.sync(code, materials, rt);

        const size_t n = table.size();
        atoms.setRows(0, n);
        atoms.add<Pos>({.buffers = 3});
        atoms.add<Vel>({.buffers = 3});
        atoms.add<Force>({.buffers = 2});
        uploadHost<Pos, PX, PY, PZ>();
        uploadHost<Vel, VX, VY, VZ>();
        uploadHost<Force, FX, FY, FZ>();

        const Compute::CompileOptions opts{.defaultDevice = "gpu0", .defaultVariant = "wgpu"};
        if constexpr (IsForce) {
            auto fn = Compute::fn<Boundaries::WallForce>("force");
            fn.impl("wgpu", Boundaries::Wgpu::wallForce, &Boundaries::Wgpu::kWallForceShader);
            step = rt.compile("bench.walls.force", fn, opts, atoms, code, materials);
        } else {
            auto fn = Compute::fn<Boundaries::WallConstraint>("constrain");
            fn.impl("wgpu", Boundaries::Wgpu::wallConstraint, &Boundaries::Wgpu::kWallConstraintShader);
            step = rt.compile("bench.walls.constrain", fn, opts, atoms, code, materials);
        }
        // Прогрев для резидентности буферов и шейдеров на GPU.
        step();
        if constexpr (!IsForce) restoreGpu();
    }
    ~GpuTubeFixture() override {
        step.close();
        code.close();
        materials.close();
        atoms.close();
        rt.removeDevice("gpu0");
    }
    template<class Tag, class X, class Y, class Z>
    void uploadHost() {
        auto w = atoms.field<Tag>(0).write(cpu.memory());
        auto view = Data::Cpu::write<Tag>(*w, table.size());
        std::ranges::copy(initial.span<X>(), view.column(0).begin());
        std::ranges::copy(initial.span<Y>(), view.column(1).begin());
        std::ranges::copy(initial.span<Z>(), view.column(2).begin());
        atoms.field<Tag>(0).publish(std::move(*w));
    }
    template<class Tag, class X, class Y, class Z>
    void restoreGpuField() {
        const size_t n = table.size();
        const size_t cap = Data::FieldSchema::round(n);
        auto& versions = atoms.field<Tag>(0);
        auto w = versions.write(gpu.memory());
        if (!w) {
            gpu.device().wait();
            rt.serveAll();
            w = versions.write(gpu.memory());
        }
        auto& buf = Transfer::Wgpu::buffer(*w);
        gpu.device().writeBuffer(buf, 0, std::as_bytes(initial.span<X>()));
        gpu.device().writeBuffer(buf, cap * sizeof(float), std::as_bytes(initial.span<Y>()));
        gpu.device().writeBuffer(buf, 2 * cap * sizeof(float), std::as_bytes(initial.span<Z>()));
        versions.publish(std::move(*w));
    }
    void restoreGpu() {
        restoreGpuField<Pos, PX, PY, PZ>();
        restoreGpuField<Vel, VX, VY, VZ>();
    }
    void prepare() override {
        if constexpr (!IsForce) restoreGpu();
    }
    void run(Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        step();
    }
    TubeInput gpuState() {
        TubeInput result{table};
        auto& hostExec = rt.hostExecutor();
        auto& hostMem = hostExec.memory();
        const auto back = [&]<class Tag, class X, class Y, class Z>() {
            const size_t n = table.size();
            auto& v = atoms.field<Tag>(0);
            const auto snap = v.source().latest();
            auto delivery = v.read(*snap, hostMem);
            while (delivery.completion().status() == Transfer::Completion::Status::Pending) {
                rt.serveAll();
                hostMem.serve();
            }
            delivery.completion().requireReady();
            const auto view = Data::Cpu::read<Tag>(delivery.read(), n);
            std::ranges::copy(view.column(0), result.table.span<X>().begin());
            std::ranges::copy(view.column(1), result.table.span<Y>().begin());
            std::ranges::copy(view.column(2), result.table.span<Z>().begin());
        };
        if constexpr (IsForce) {
            back.template operator()<Force, FX, FY, FZ>();
        } else {
            back.template operator()<Pos, PX, PY, PZ>();
            back.template operator()<Vel, VX, VY, VZ>();
        }
        return result;
    }

    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    Tasks::Team team;
    std::shared_ptr<::Wgpu::Instance> gpuInstance;
    Machine::GpuDevice gpu;
    Compute::Runtime rt;
    Data::Table atoms;
    Boundaries::Domain domain;
    Boundaries::WallLaws laws;
    Data::Array<Geometry::Instruction> code{1};
    Data::Array<Boundaries::Material> materials{1};
    Compute::Compiled step;
};

using GpuTubeConstraint = GpuTubeFixture<false>;
using GpuTubeForce = GpuTubeFixture<true>;

/// A CPU stage over the rows on `workers` threads (Tasks::Workers) of the pool.
template<class Stage>
void onCpu(Run& run, Particles& table, Stage&& stage) {
    auto execute = run.trace().span(Phase::Execute);
    Tasks::benchPool().forPartitions(table.size(), run.value<Tasks::Workers>(),
                                     [&](size_t begin, size_t end) { stage(table, begin, end); });
}

} // namespace

BENCH_GROUP(Walls) { bench.config.sizes = Sizes; }

BENCH_WORK(Walls, Constrain, TubeInput, "hard tube walls: project and reflect the ~10% in walls") {
    work.input(tubeInput);
    work.check(near);
    work.reference("cpu");
}

BENCH_IMPLEMENTATION(Walls, Constrain, "cpu", TubeParticles) {
    const Field geometry{tube()};
    const Walls walls{geometry};
    impl.axis<Tasks::Workers>();
    impl.output([](TubeParticles& p) { return p.state(); });
    impl.measure([&](TubeParticles& p, Run& run) {
        onCpu(run, p.table, [&](Particles& t, size_t begin, size_t end) { walls.constrain(rows(t, begin, end)); });
    });
}

BENCH_IMPLEMENTATION(Walls, Constrain, "gpu", GpuTubeConstraint) {
    impl.output([](GpuTubeConstraint& p) { return p.gpuState(); });
    impl.measure([](GpuTubeConstraint& p, Run& run) { p.run(run); });
}

BENCH_WORK(Walls, SoftForces, TubeInput, "soft tube walls, layer 0.5 thick") {
    work.input(tubeInput);
    work.check(near);
    work.reference("cpu");
}

BENCH_IMPLEMENTATION(Walls, SoftForces, "cpu", TubeParticles) {
    const Field geometry{tube()};
    const Walls walls{geometry, {Laws::Soft::make(10, 0.5f, 6)}};
    impl.axis<Tasks::Workers>();
    impl.output([](TubeParticles& p) { return p.state(); });
    impl.measure([&](TubeParticles& p, Run& run) {
        onCpu(run, p.table, [&](Particles& t, size_t begin, size_t end) {
            const auto cut = [&](std::span<float> column) { return column.subspan(begin, end - begin); };
            walls.addForces(cut(t.span<PX>()), cut(t.span<PY>()), cut(t.span<PZ>()), cut(t.span<FX>()),
                            cut(t.span<FY>()), cut(t.span<FZ>()));
        });
    });
}

BENCH_IMPLEMENTATION(Walls, SoftForces, "gpu", GpuTubeForce) {
    impl.output([](GpuTubeForce& p) { return p.gpuState(); });
    impl.measure([](GpuTubeForce& p, Run& run) { p.run(run); });
}

// [filter] [--filter <group|bench|mask>] [--tsv <file>] [--sweep <axis>] [--axis <axis>=<v1,v2>]
// [--list]; a group run also compares the implementations of each work.
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
