// Hot paths of the boundaries library: run `xmake run Boundaries.bench [name or group]`.
// Walls: implementations of one work side by side — cpu (one thread and all of them, the
// Tasks::Workers axis) and gpu — stages over fields of a part — each checked against cpu
// before it is measured, split into phases (BmRunner Trace). A group run prints the crossovers N*.
#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <boundaries/Space.hpp>
#include <boundariescpu/Geometry.hpp>
#include <boundariescpu/Walls.hpp>
#include <boundariescpu/Wrap.hpp>
#include <boundariescpu/Domain.hpp>
#include <boundarieswgpu/GpuGeometry.hpp>
#include <boundarieswgpu/Stages.hpp>
#include <transfercpu/Domain.hpp>
#include <transferwgpu/Domain.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Timer.hpp>
#include <tasks/Workers.hpp>
#include <lattice-tools/TypeName.hpp>

using namespace Boundaries;
using namespace Boundaries::Cpu;
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;
using Lattice::Benchmarks::Trace;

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

}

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
}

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
    const Geometry geometry{tube()};
    bench.measure<Points>([&](Points& points) { geometry.evaluate(points.x, points.y, points.z, points.out); });
}

BENCH_GROUPED(Geometry, SamplePoints, Points, "same program, one point at a time") {
    const Geometry geometry{tube()};
    bench.measure<Points>([&](Points& points) {
        float sum = 0;
        for (size_t i = 0; i < points.x.size(); ++i) sum += geometry.distance({points.x[i], points.y[i], points.z[i]});
        return sum;
    });
}

BENCH_GROUPED(Geometry, Normals, Points, "normal per point (four evaluations)") {
    const Geometry geometry{tube()};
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

::Wgpu::Device& device() {
    static ::Wgpu::Instance instance;
    static ::Wgpu::Device device{instance};
    return device;
}

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

/// The tube particles as fields of one part resident on the GPU: the versions are uploaded once.
/// A step reads them and writes new versions into buffers of its own, so iterations need no
/// reset — the input versions never change.
struct GpuTubeFields : TubeParticles {
    static constexpr bool Reuse = true;
    explicit GpuTubeFields(const TubeInput& input)
        : TubeParticles(input), host({1}, executor), gpu({2}, device(), executor),
          particles({.parts = 1, .capacity = std::max<size_t>(input.table.size(), 1)}) {
        const size_t n = table.size();
        particles.setRows(0, n, n);
        auto& parts = particles.parts();
        parts.add<Pos>({.buffers = 4});
        parts.add<Vel>({.buffers = 4});
        parts.add<Force>({.buffers = 4});
        pos = upload<Pos, PX, PY, PZ>();
        vel = upload<Vel, VX, VY, VZ>();
        force = upload<Force, FX, FY, FZ>();
        nextPos = parts.field<Pos>(0).write(gpu);
        nextVel = parts.field<Vel>(0).write(gpu);
        nextForce = parts.field<Force>(0).write(gpu);
        io = Parallel::Wgpu::PartIo{0, n};
        io.input<Pos>(0, *pos, n);
        io.input<Vel>(0, *vel, n);
        io.input<Force>(0, *force, n);
        io.output<Pos>(*nextPos);
        io.output<Vel>(*nextVel);
        io.output<Force>(*nextForce);
    }
    ~GpuTubeFields() override {
        pos.reset(), vel.reset(), force.reset(), nextPos.reset(), nextVel.reset(), nextForce.reset();
        particles.parts().close();
        while (!particles.parts().idle()) gpu.serve();
        gpu.close();
        host.close();
        while (gpu.drain().status() == Transfer::Completion::Status::Pending) gpu.serve();
    }
    template<class Field, class X, class Y, class Z>
    std::optional<Transfer::ReadLease> upload() {
        auto& versions = particles.parts().field<Field>(0);
        auto write = versions.write(host);
        const auto view = Data::Cpu::write<Field>(*write, table.size());
        std::ranges::copy(table.span<X>(), view.template column<typename Field::X>().begin());
        std::ranges::copy(table.span<Y>(), view.template column<typename Field::Y>().begin());
        std::ranges::copy(table.span<Z>(), view.template column<typename Field::Z>().begin());
        const auto delivery = versions.read(versions.publish(std::move(*write)), gpu);
        while (delivery.completion().status() == Transfer::Completion::Status::Pending) gpu.serve();
        return delivery.read();
    }
    /// The new versions on the device, for the check against cpu: what the kernel did not write
    /// stays as it was.
    TubeInput gpuState(bool velocities, bool forces) {
        TubeInput result{table};
        const auto back = [&]<class X, class Y, class Z>(Transfer::WriteLease& lease) {
            const size_t n = table.size();
            const auto bytes = device().readBuffer(Transfer::Wgpu::buffer(lease), 0, 3 * n * sizeof(float));
            const auto* values = reinterpret_cast<const float*>(bytes.data());
            std::copy(values, values + n, result.table.span<X>().begin());
            std::copy(values + n, values + 2 * n, result.table.span<Y>().begin());
            std::copy(values + 2 * n, values + 3 * n, result.table.span<Z>().begin());
        };
        if (velocities) {
            back.template operator()<PX, PY, PZ>(*nextPos);
            back.template operator()<VX, VY, VZ>(*nextVel);
        }
        if (forces) back.template operator()<FX, FY, FZ>(*nextForce);
        return result;
    }
    Inline executor;
    Transfer::Cpu::Domain host;
    Transfer::Wgpu::Domain gpu;
    ParticleDynamics::Particles particles;
    std::optional<Transfer::ReadLease> pos, vel, force;
    std::optional<Transfer::WriteLease> nextPos, nextVel, nextForce;
    Parallel::Wgpu::PartIo io{0, 0};
};

/// The tube as a domain whose walls follow a law: what the stages over fields read.
struct TubeLaws {
    Boundaries::Cpu::Domain domain{Space(glm::vec3(0.0f), glm::vec3(10.0f)), tube()};
    Boundaries::Cpu::WallLaws laws{domain};
};

/// Hard tube walls over the fields on the GPU; the kernel is built with the fixture, not measured.
struct GpuTubeConstraint : GpuTubeFields {
    explicit GpuTubeConstraint(const TubeInput& input)
        : GpuTubeFields(input), model(tube.laws), kernel(model, particles, device()) {}
    TubeLaws tube;
    Boundaries::WallConstraint model;
    Boundaries::Wgpu::WallConstraint kernel;
};

/// Soft tube walls, a layer 0.5 thick.
struct GpuTubeForce : GpuTubeFields {
    explicit GpuTubeForce(const TubeInput& input)
        : GpuTubeFields(input), model(soft(tube.laws)), kernel(model, particles, device()) {}
    static Boundaries::Cpu::WallLaws& soft(Boundaries::Cpu::WallLaws& laws) {
        (void)laws.setLaw("soft");
        laws.setStiffness(10), laws.setRange(0.5f), laws.setExponent(6);
        return laws;
    }
    TubeLaws tube;
    Boundaries::WallForce model;
    Boundaries::Wgpu::WallForce kernel;
};

/// One GPU step: record, submit, wait; the GPU time of the pass comes from the timer.
template<class Record>
void stepOnGpu(Trace& trace, ::Wgpu::Timer& timer, Record&& record) {
    ::Wgpu::CommandList commands{device()};
    {
        auto prepare = trace.span(Phase::Prepare);
        record(commands);
    }
    {
        auto issue = trace.span(Phase::Issue);
        commands.submit();
    }
    {
        auto complete = trace.span(Phase::Complete);
        device().wait();
    }
    trace.deferIntervals(timer);
}

/// A CPU stage over the rows on `workers` threads (Tasks::Workers) of the pool.
template<class Stage>
void onCpu(Run& run, Particles& table, Stage&& stage) {
    auto execute = run.trace().span(Phase::Execute);
    Tasks::benchPool().forPartitions(table.size(), run.value<Tasks::Workers>(),
                                     [&](size_t begin, size_t end) { stage(table, begin, end); });
}

}

BENCH_GROUP(Walls) { bench.config.sizes = Sizes; }

BENCH_WORK(Walls, Constrain, TubeInput, "hard tube walls: project and reflect the ~10% in walls") {
    work.input(tubeInput);
    work.check(near);
    work.reference("cpu");
}

BENCH_IMPLEMENTATION(Walls, Constrain, "cpu", TubeParticles) {
    const Geometry geometry{tube()};
    const Walls walls{geometry};
    impl.axis<Tasks::Workers>();
    impl.output([](TubeParticles& p) { return p.state(); });
    impl.measure([&](TubeParticles& p, Run& run) {
        onCpu(run, p.table, [&](Particles& t, size_t begin, size_t end) { walls.constrain(rows(t, begin, end)); });
    });
}

BENCH_IMPLEMENTATION(Walls, Constrain, "gpu", GpuTubeConstraint) {
    ::Wgpu::Timer timer{device(), 1024, "bench/walls"};
    impl.output([](GpuTubeConstraint& p) { return p.gpuState(true, false); });
    impl.measure([&](GpuTubeConstraint& p, Run& run) {
        p.kernel.timer = &timer;
        stepOnGpu(run.trace(), timer, [&](::Wgpu::CommandList& commands) { p.kernel.record(commands, p.io); });
    });
}

BENCH_WORK(Walls, SoftForces, TubeInput, "soft tube walls, layer 0.5 thick") {
    work.input(tubeInput);
    work.check(near);
    work.reference("cpu");
}

BENCH_IMPLEMENTATION(Walls, SoftForces, "cpu", TubeParticles) {
    const Geometry geometry{tube()};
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
    ::Wgpu::Timer timer{device(), 1024, "bench/walls"};
    impl.output([](GpuTubeForce& p) { return p.gpuState(false, true); });
    impl.measure([&](GpuTubeForce& p, Run& run) {
        p.kernel.timer = &timer;
        stepOnGpu(run.trace(), timer, [&](::Wgpu::CommandList& commands) { p.kernel.record(commands, p.io); });
    });
}

// [filter] [--filter <group|bench|mask>] [--tsv <file>] [--sweep <axis>] [--axis <axis>=<v1,v2>]
// [--list]; a group run also compares the implementations of each work.
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
