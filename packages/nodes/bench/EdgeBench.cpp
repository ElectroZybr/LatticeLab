#include "EdgeBench.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

#include <lbm-runner/Benchmarks.hpp>
#include <transfer/Transfer.hpp>
#include <transfercpu/Storage.hpp>
#include <transferwgpu/Transport.hpp>

namespace Nodes::EdgeBench {

std::optional<Target>& current() {
    static std::optional<Target> target;
    return target;
}

Target require() {
    if (!current()) throw std::runtime_error("no GPU to measure an edge to");
    return *current();
}

// One buffer of `bytes` in host memory and a GPU transport to copy it, in both directions.
struct Copy : Lattice::Fixture {
    static constexpr bool Reuse = true;

    explicit Copy(std::size_t bytes)
        : target(require()), layout{bytes, 64, 1}, source({9, 1}, target.host->provider(), layout),
          gpuPool(target.gpu->provider(), layout), hostPool(target.host->provider(), layout),
          transport(target.gpu->device(), {.inFlight = 1, .stagingBytes = std::max<std::uint64_t>(bytes, 1)}) {
        auto write = source.write();
        if (!write) throw std::runtime_error("edge bench: no memory for the source");
        std::ranges::fill(Transfer::Cpu::map(*write), std::byte{7});
        input = write->publish();
    }

    Transfer::Operation start(const Transfer::Snapshot& from, Transfer::BufferPool& pool) {
        auto destination = pool.acquire();
        if (!destination) throw std::runtime_error("edge bench: the pool is busy");
        const Transfer::ByteRange all{0, layout.bytes};
        return transport.start({from, Transfer::Candidate{from, std::move(*destination)}, Transfer::TransferMode::Full,
                                Transfer::RangeSet{layout.bytes, std::span{&all, 1}}});
    }

    void wait(Async::Completion completion) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (completion.status() == Async::Completion::Status::Pending) {
            transport.serve();
            if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("edge bench: timed out");
            std::this_thread::yield();
        }
        completion.requireReady();
    }

    Target target;
    Transfer::Layout layout;
    Transfer::Source source;
    Transfer::BufferPool gpuPool, hostPool;
    std::optional<Transfer::Snapshot> input;
    // Its own: the domain's slots and staging belong to the data running through them.
    Transfer::Wgpu::Transport transport;
};

// The copy down needs data on the GPU first.
struct Downloaded : Copy {
    explicit Downloaded(std::size_t bytes) : Copy(bytes), uploaded(start(*input, gpuPool)) {
        wait(uploaded.completion());
    }
    Transfer::Operation uploaded;
};

void setTarget(std::optional<Target> target) { current() = target; }

namespace {

using namespace Lattice::Benchmarks;

Topology::Measured fitted(const BenchResult& result) {
    std::vector<ComplexityPoint> points;
    for (const PointResult& point : result.points)
        for (const StageResult& stage : point.stages)
            for (const CapabilityMetrics& capability : stage.capabilities) {
                if (capability.capability != Time::capabilityName()) continue;
                const auto& metrics = capability.metrics;
                for (std::size_t i = 0; i < metrics.schema.size() && i < metrics.values.size(); ++i)
                    if (metrics.schema[i].name == "median") points.push_back({double(point.n), metrics.values[i]});
            }
    const auto fit = fitAffine(points);
    Topology::Measured measured;
    if (!fit.valid) return measured;
    if (fit.fixed >= 0) measured.latency = Topology::Seconds{fit.fixed * 1e-9};
    if (fit.per > 0) measured.bandwidth = 1e9 / fit.per;
    return measured;
}

// One session for both benches of the group, whatever it prints at its start.
Result runGroup() {
    Result measured;
    disableResultCallback();
    setCompleteCallback([&measured](const BenchResult& done) {
        (done.name == "EdgeUpload" ? measured.upload : measured.download) = fitted(done);
    });
    struct Reset {
        ~Reset() { resetCallbacks(); }
    } reset;
    runFiltered("Edges");
    return measured;
}

}

Result measure(Target target) {
    const auto previous = current();
    struct Restore {
        std::optional<Target> target;
        ~Restore() { current() = target; }
    } restore{previous};
    current() = target;
    return runGroup();
}

}

using Lattice::Benchmarks::Trace;
using Nodes::EdgeBench::Copy;
using Nodes::EdgeBench::Downloaded;

BENCH_GROUP(Edges) {
    bench.config.sizes = {4 << 10, 64 << 10, 1 << 20, 16 << 20, 64 << 20};
    bench.config.samples = 5;
}

BENCH_GROUPED(Edges, EdgeUpload, Copy, "host memory to a GPU; bytes") {
    bench.measure<Copy>([](Copy& fixture, Trace&) {
        auto operation = fixture.start(*fixture.input, fixture.gpuPool);
        fixture.wait(operation.completion());
        return fixture.layout.bytes;
    });
}

BENCH_GROUPED(Edges, EdgeDownload, Downloaded, "a GPU to host memory; bytes") {
    bench.measure<Downloaded>([](Downloaded& fixture, Trace&) {
        auto operation = fixture.start(fixture.uploaded.result(), fixture.hostPool);
        fixture.wait(operation.completion());
        return fixture.layout.bytes;
    });
}
