#include <lbm-runner/Benchmarks.hpp>

#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include <boundaries-cpu/Register.hpp>
#include <boundaries/WallLaws.hpp>
#include <classicmd/Atoms.hpp>
#include <classicmd/FillRegion.hpp>
#include <compute-cpu/Executor.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Publication.hpp>
#include <forcefields-cpu/Register.hpp>
#include <forcefields/Pairs.hpp>
#include <geometry/Shape.hpp>
#include <integrators-cpu/Register.hpp>
#include <integrators/Schemes.hpp>
#include <machine/CpuDevice.hpp>
#include <tasks/Workers.hpp>

namespace {

using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;
using Lattice::Benchmarks::Trace;

struct LiveInput { size_t atoms; };

struct LiveWorld : Lattice::Fixture {
    static constexpr size_t Parts = 4;
    static constexpr size_t WindowRows = 40;
    static constexpr size_t WindowFirst = 240;

    explicit LiveWorld(size_t count, bool runLoop)
        : events(std::make_shared<Machine::Events>()), cpu({}, Transfer::DomainId{1}, events, true),
          atoms({.parts = Parts, .capacity = (count + Parts - 1) / Parts}), domain(Geometry::Shape::sphere(1.5f)),
          laws(domain), integrator(ForceFields::Pairs::StableStep),
          particles(atoms.parts(), {atoms.parts().id<Pos>(), atoms.parts().id<ClassicMD::DataId>()}) {
        Compute::Cpu::addDevice(runtime, "cpu0", cpu);
        Integrators::Cpu::registerKernels(runtime);
        Boundaries::Cpu::registerKernels(runtime);
        ForceFields::Cpu::registerKernels(runtime);
        ClassicMD::fillRegion(atoms, cpu.memory(), domain, count, 0.05f, 1.0f, 0.2f);
        Compute::Flow interactions("interactions");
        interactions.add(laws.flow()).add(lj.flow());
        auto flow = integrator.buildStep(interactions);
        flow.bind(atoms.parts()).publish(particles);
        compiled = runtime.compile("step", flow);
        binaryOut.resize(WindowRows * 11 * sizeof(float));
        if (runLoop) {
            thread = std::thread([this] {
                while (!stop.load(std::memory_order_relaxed)) {
                    compiled();
                    std::this_thread::sleep_for(std::chrono::milliseconds(16));
                }
            });
        }
    }

    ~LiveWorld() {
        if (thread.joinable()) {
            stop.store(true, std::memory_order_relaxed);
            thread.join();
        }
        compiled.close();
        particles.close();
        atoms.parts().close();
        runtime.clearDevices();
    }

    size_t readSnapshotBinary(size_t first, size_t count) {
        auto& table = atoms.parts();
        const auto fields = table.fields();
        size_t partOffset = 0, outRow = 0;
        const size_t end = first + count;
        for (size_t part = 0; part < table.count() && partOffset < end; ++part) {
            const size_t partRows = atoms.rows(part);
            const size_t partEnd = partOffset + partRows;
            if (partEnd > first) {
                const size_t from = std::max(first, partOffset) - partOffset;
                const size_t to = std::min(end, partEnd) - partOffset;
                const size_t n = to - from;
                size_t colOffset = 0;
                for (const auto fid : fields) {
                    const auto latest = table.field(fid, part).source().latest();
                    if (latest) {
                        const auto lease = latest->read();
                        const auto& schema = table.schema(fid);
                        const auto view = Data::Cpu::columns(lease, schema);
                        const size_t avail = view.rows();
                        const size_t copy = from < avail ? std::min(n, avail - from) : 0;
                        for (size_t c = 0; c < schema.columns.size(); ++c) {
                            const size_t elem = schema.columns[c].type.size;
                            std::byte* dst = binaryOut.data() + ((colOffset + c) * count + outRow) * elem;
                            if (copy > 0) std::memcpy(dst, view.element(c, from), copy * elem);
                        }
                    }
                    colOffset += table.schema(fid).columns.size();
                }
                outRow += n;
            }
            partOffset = partEnd;
        }
        return outRow * 11;
    }

    std::shared_ptr<Machine::Events> events;
    Machine::CpuDevice cpu;
    ClassicMD::Atoms atoms;
    Boundaries::Domain domain;
    Boundaries::WallLaws laws;
    Integrators::Verlet integrator;
    ForceFields::LennardJonesForce lj;
    Compute::Runtime runtime;
    Compute::Compiled compiled;
    Data::Publication particles;
    std::atomic<bool> stop{false};
    std::vector<std::byte> binaryOut;
    std::thread thread;
};

struct IdleWorld : LiveWorld {
    using Input = LiveInput;
    static constexpr bool Reuse = true;
    explicit IdleWorld(const Input& input) : LiveWorld(input.atoms, false) {}
};

struct ActiveLoopWorld : LiveWorld {
    using Input = LiveInput;
    static constexpr bool Reuse = true;
    explicit ActiveLoopWorld(const Input& input) : LiveWorld(input.atoms, true) {}
};

} // namespace

BENCH_GROUP(LiveTable) { bench.config.sizes = {1'000}; }

BENCH_WORK(LiveTable, StepWithPairs, LiveInput, "full ClassicMD Verlet + Pairs step of N atoms in 4 parts") {
    work.input([](size_t n) { return LiveInput{n}; });
}

BENCH_IMPLEMENTATION(LiveTable, StepWithPairs, "cpu", IdleWorld) {
    impl.measure([](IdleWorld& w, Trace& trace) {
        auto span = trace.span(Phase::Execute);
        w.compiled();
        return w.atoms.parts().count();
    });
}

BENCH_WORK(LiveTable, ReadWindow40, LiveInput,
           "read 40 rows x 11 cols under active ClassicMD loop vs direct snapshot") {
    work.input([](size_t n) { return LiveInput{n}; });
}

BENCH_IMPLEMENTATION(LiveTable, ReadWindow40, "snapshot_binary_under_loop", ActiveLoopWorld) {
    impl.measure([](ActiveLoopWorld& w, Trace& trace) {
        auto span = trace.span(Phase::Execute);
        return w.readSnapshotBinary(LiveWorld::WindowFirst, LiveWorld::WindowRows);
    });
}
