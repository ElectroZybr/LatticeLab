#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>

#include <compute/Heft.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;

struct CountInput { size_t n; };

Compute::ProgramSnapshot makeSyntheticDag(size_t opCount, uint64_t step) {
    Compute::ProgramSnapshot snap;
    snap.id = 1;
    snap.name = "bench/step";
    snap.parts = 2;
    snap.stepCount = step;
    snap.partRows = {50000, 50000};
    snap.stages.reserve(opCount);
    snap.ops.reserve(opCount);
    snap.opTimings.reserve(opCount);
    double cursor = 0.0;
    for (size_t i = 0; i < opCount; ++i) {
        std::string name = "op" + std::to_string(i);
        snap.stages.push_back({name, {"cpu0", "gpu0"}});
        snap.ops.push_back({.id = uint32_t(i),
                            .path = name,
                            .stageName = name,
                            .opKey = name,
                            .deviceId = (i % 2 == 0) ? "cpu0" : "gpu0",
                            .part = i % 2});
        const double dur = double(15 + (i % 7) * 5);
        snap.opTimings.push_back({cursor, cursor + dur, dur});
        cursor += dur;
        if (i > 0) {
            snap.edges.push_back({.fromOp = uint32_t(i - 1),
                                  .toOp = uint32_t(i),
                                  .resourceName = "Pos",
                                  .part = i % 2,
                                  .bytes = 600000});
        }
        if (i >= 2) {
            snap.edges.push_back({.fromOp = uint32_t(i - 2),
                                  .toOp = uint32_t(i),
                                  .resourceName = "Force",
                                  .part = i % 2,
                                  .bytes = 600000});
        }
    }
    snap.lastStepUs = 200.0;
    return snap;
}

struct HeftFixture : Lattice::Fixture {
    using Input = CountInput;
    static constexpr bool Reuse = true;

    explicit HeftFixture(const Input& input)
        : devices{"cpu0", "gpu0"}, placement(devices, {{"*", "*", "cpu0", "*"}}), snap(makeSyntheticDag(input.n, 1)) {
        heft.warmupSteps = 2;
        heft.replanInterval = 1'000'000;
        heft.hysteresis = 0.0;
        // Drive warmup to active phase before measuring steady observe/replan.
        for (uint64_t s = 1; s <= 10 && heft.phase() != "active"; ++s) {
            snap.stepCount = s;
            for (auto& op : snap.ops)
                op.deviceId = Compute::resolvePlacement(placement.rules(), op.stageName, op.part, "cpu0", snap.name);
            heft.observe(snap, devices, placement);
        }
        for (auto& op : snap.ops)
            op.deviceId = Compute::resolvePlacement(placement.rules(), op.stageName, op.part, "cpu0", snap.name);
    }

    std::vector<std::string> devices;
    Compute::PlacementTable placement;
    Compute::ProgramSnapshot snap;
    Compute::HeftProgramState heft;
};

} // namespace

BENCH_GROUP(ComputeScheduler) { bench.config.sizes = {4, 16, 64}; }

BENCH_WORK(ComputeScheduler, Heft, CountInput, "HeftProgramState host-thread observe and replan for N-op DAG") {
    work.input([](size_t n) { return CountInput{n}; });
}

BENCH_IMPLEMENTATION(ComputeScheduler, Heft, "observe_steady", HeftFixture) {
    impl.measure([](HeftFixture& f, Run& run) {
        auto span = run.trace().span(Phase::Execute);
        ++f.snap.stepCount;
        f.heft.observe(f.snap, f.devices, f.placement);
    });
}

BENCH_IMPLEMENTATION(ComputeScheduler, Heft, "replan", HeftFixture) {
    impl.measure([](HeftFixture& f, Run& run) {
        auto span = run.trace().span(Phase::Execute);
        f.heft.replanIfReady(f.snap, f.devices, f.placement);
    });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
