#include <lbm-runner/Benchmarks.hpp>
#include <Lattice/kernel/PipelineAPI.hpp>
#include <boundaries/Shape.hpp>
#include <boundariescpu/Stages.hpp>
#include <classicmd/Atoms.hpp>
#include <classicmd/FillRegion.hpp>
#include <data/TableAdapter.hpp>
#include <forcefieldscpu/Stages.hpp>
#include <integrators/Stages.hpp>
#include <parallelcpu/Executor.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <tasks/Loop.hpp>
#include <tasks/Queue.hpp>
#include <tasks/Team.hpp>
#include <tasks/Workers.hpp>
#include <transfercpu/Domain.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

namespace {

using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;
using Lattice::Benchmarks::Trace;

struct LiveInput { size_t atoms; };

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

struct LiveWorld : Lattice::Fixture {
    static constexpr size_t Parts = 4;
    static constexpr size_t WindowRows = 40;
    static constexpr size_t WindowFirst = 240;

    explicit LiveWorld(size_t count, bool runLoop)
        : atoms({.parts = Parts, .capacity = (count + Parts - 1) / Parts}), team(Tasks::benchPool()),
          adapter(atoms.parts(), memory), loop(step, commands, std::chrono::milliseconds(16)) {
        ClassicMD::fillRegion(atoms, memory, domain, count, 0.05f, 1.0f, 0.2f);
        program.setStages({{&predict, &predictCpu},
                           {&wrap, &wrapCpu},
                           {&walls, &wallsCpu},
                           {&wallForce, &wallForceCpu},
                           {&pairs, &pairsCpu},
                           {&correct, &correctCpu}});
        publish.setStages({&particles});
        step.setStages({&program, &publish});
        binaryOut.resize(WindowRows * 11 * sizeof(float));
        if (runLoop) {
            thread = std::thread([this] { loop.run(); });
            while (!commands.serving()) std::this_thread::yield();
        }
    }

    ~LiveWorld() {
        if (thread.joinable()) {
            loop.requestStop();
            thread.join();
        }
        publish.setStages({});
        atoms.parts().close();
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

    Inline executor;
    Transfer::Cpu::Domain memory{{1}, executor};
    ClassicMD::Atoms atoms;
    Boundaries::Cpu::Domain domain{Boundaries::Shape::sphere(1.5f)};
    Boundaries::Cpu::WallLaws laws{domain};
    Tasks::Team team;
    float dt = ForceFields::Pairs::StableStep;
    Integrators::VerletPredict predict{dt};
    Integrators::Cpu::VerletPredict predictCpu{predict, atoms};
    Boundaries::Wrap wrap{domain.space()};
    Boundaries::Cpu::Wrap wrapCpu{wrap, atoms};
    Boundaries::WallConstraint walls{laws};
    Boundaries::Cpu::WallConstraint wallsCpu{walls, atoms};
    Boundaries::WallForce wallForce{laws};
    Boundaries::Cpu::WallForce wallForceCpu{wallForce, atoms};
    ForceFields::Pairs pairs{domain.space()};
    ForceFields::Cpu::Pairs pairsCpu{pairs, atoms};
    Integrators::VerletCorrect correct{dt};
    Integrators::Cpu::VerletCorrect correctCpu{correct, atoms};
    Parallel::Cpu::Executor program{atoms.parts(), memory, team};
    ParticleDynamics::ParticleSource<ClassicMD::DataId> particles{atoms, memory};
    Lattice::Pipeline publish, step;
    Data::TableAdapter adapter;
    Tasks::Queue commands;
    Tasks::Loop loop;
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
        w.step.run();
        return w.atoms.parts().count();
    });
}

BENCH_WORK(LiveTable, ReadWindow40, LiveInput,
           "read 40 rows x 11 cols under active ClassicMD loop vs direct snapshot") {
    work.input([](size_t n) { return LiveInput{n}; });
}

BENCH_IMPLEMENTATION(LiveTable, ReadWindow40, "idle_adapter", IdleWorld) {
    impl.measure([](IdleWorld& w, Trace& trace) {
        auto span = trace.span(Phase::Execute);
        return w.adapter.readRows(LiveWorld::WindowFirst, LiveWorld::WindowRows).size();
    });
}

BENCH_IMPLEMENTATION(LiveTable, ReadWindow40, "queue_call_under_loop", ActiveLoopWorld) {
    impl.measure([](ActiveLoopWorld& w, Trace& trace) {
        auto span = trace.span(Phase::Execute);
        return w.commands.call(
            [&] { return w.adapter.readRows(LiveWorld::WindowFirst, LiveWorld::WindowRows).size(); });
    });
}

BENCH_IMPLEMENTATION(LiveTable, ReadWindow40, "snapshot_binary_under_loop", ActiveLoopWorld) {
    impl.measure([](ActiveLoopWorld& w, Trace& trace) {
        auto span = trace.span(Phase::Execute);
        return w.readSnapshotBinary(LiveWorld::WindowFirst, LiveWorld::WindowRows);
    });
}
