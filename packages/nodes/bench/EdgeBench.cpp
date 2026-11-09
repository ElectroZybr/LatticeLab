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
#include <transferfabric/Fabric.hpp>
#include <transferwgpu/Transport.hpp>

#include "../nodes/Network.hpp"
#include "../nodes/PullSink.hpp"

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

    explicit Copy(std::size_t bytes, std::size_t slots = 1, std::uint64_t chunk = Transfer::Wgpu::Limits{}.chunkBytes)
        : target(require()), layout{bytes, 64, 1}, source({9, 1}, target.host->provider(), layout),
          gpuPool(target.gpu->provider(), layout), hostPool(target.host->provider(), layout),
          transport(
              target.gpu->device(),
              {.inFlight = slots, .stagingBytes = std::max<std::uint64_t>(bytes * slots, 1), .chunkBytes = chunk}) {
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
    explicit Downloaded(std::size_t bytes, std::size_t slots = 1,
                        std::uint64_t chunk = Transfer::Wgpu::Limits{}.chunkBytes)
        : Copy(bytes, slots, chunk), uploaded(start(*input, gpuPool)) {
        wait(uploaded.completion());
    }
    Transfer::Operation uploaded;
};

// Stages overlap when the copy goes in chunks: they are told apart only whole.
struct WholeUpload : Copy {
    explicit WholeUpload(std::size_t bytes) : Copy(bytes, 1, 0) {}
};

struct WholeDownload : Downloaded {
    explicit WholeDownload(std::size_t bytes) : Downloaded(bytes, 1, 0) {}
};

struct Duplex : Downloaded {
    explicit Duplex(std::size_t bytes) : Downloaded(bytes, 2, 0) {}
};

using Clock = std::chrono::steady_clock;

// The wall of a copy split in what the host copied and what was left: the bus.
void split(Lattice::Benchmarks::Trace& trace, Clock::time_point started, std::uint64_t hostNanoseconds,
           std::uint64_t bytes) {
    using Lattice::Benchmarks::Phase;
    using Lattice::Benchmarks::TimeSource;
    const double wall = std::chrono::duration<double, std::nano>(Clock::now() - started).count();
    trace.duration(Phase::Prepare, double(hostNanoseconds), "memory", bytes, TimeSource::Host);
    trace.duration(Phase::TransferIn, std::max(wall - double(hostNanoseconds), 0.0), "bus", bytes, TimeSource::Host);
}

std::optional<NetTarget>& currentNet() {
    static std::optional<NetTarget> target;
    return target;
}

NetTarget requireNet() {
    if (!currentNet()) throw std::runtime_error("no node to measure the edge to");
    return *currentNet();
}

// One version after another to the node on the other end: it says when each has arrived whole.
struct Sent : Lattice::Fixture {
    static constexpr bool Reuse = true;
    static constexpr std::size_t Buffers = 4;

    explicit Sent(std::size_t bytes)
        : target(requireNet()), peer(connect(target)), channel(++lastChannel()), layout{bytes, 64, 1},
          source({9, 2}, memory, layout, {.buffers = Buffers}), publisher(source, *peer, channel, 1) {
        // Filled once: what is measured is the network, not writing the data.
        std::vector<Transfer::Source::Write> writes;
        for (std::size_t i = 0; i < Buffers; ++i) {
            auto write = source.write();
            if (!write) throw std::runtime_error("edge bench: no memory for the source");
            std::ranges::fill(Transfer::Cpu::map(write->lease()), std::byte{7});
            writes.push_back(std::move(*write));
        }
        writes.clear();
        auto listening = target.network->pull(target.peer, channel);
        wait(listening);
        listening.get();
    }

    ~Sent() {
        publisher.close();
        target.network->stopPull(target.peer, channel);
    }

    void send() {
        auto arrived = peer->receive(PullSink::Tag);
        auto write = source.write();
        if (!write) throw std::runtime_error("edge bench: the source is busy");
        latest = write->publish(Transfer::Changes::full());
        wait(arrived);
        arrived.get();
    }

    template<typename Result>
    void wait(const Result& result) {
        const auto deadline = Clock::now() + std::chrono::seconds(30);
        while (result.status() == Async::Completion::Status::Pending) {
            target.network->serve();
            publisher.serve();
            if (Clock::now() >= deadline) throw std::runtime_error("edge bench: timed out");
        }
    }

    static std::uint32_t& lastChannel() {
        static std::uint32_t channel = 0;
        return channel;
    }

    static std::shared_ptr<::Fabric::Peer> connect(const NetTarget& target) {
        auto connected = target.network->data(target.peer);
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        while (connected.status() == Async::Completion::Status::Pending) {
            target.network->serve();
            if (Clock::now() >= deadline) throw std::runtime_error("edge bench: no data connection");
        }
        connected.get();
        return target.network->dataPeer(target.peer);
    }

    NetTarget target;
    std::shared_ptr<::Fabric::Peer> peer;
    std::uint32_t channel;
    Transfer::Layout layout;
    Transfer::Cpu::Provider memory{Transfer::DomainId{0xFFFF'FF03}};
    Transfer::Source source;
    Transfer::Fabric::Publisher publisher;
    std::optional<Transfer::Snapshot> latest;
};

void setTarget(std::optional<Target> target) { current() = target; }

namespace {

using namespace Lattice::Benchmarks;

std::vector<ComplexityPoint> points(const BenchResult& result, std::string_view capability, std::string_view metric) {
    std::vector<ComplexityPoint> found;
    for (const PointResult& point : result.points)
        for (const StageResult& stage : point.stages)
            for (const CapabilityMetrics& at : stage.capabilities) {
                if (at.capability != capability) continue;
                const auto& metrics = at.metrics;
                for (std::size_t i = 0; i < metrics.schema.size() && i < metrics.values.size(); ++i)
                    if (metrics.schema[i].name == metric) found.push_back({double(point.n), metrics.values[i]});
            }
    return found;
}

Topology::Measured fitted(const BenchResult& result) {
    const auto fit = fitAffine(points(result, Time::capabilityName(), "median"));
    Topology::Measured measured;
    if (!fit.valid) return measured;
    if (fit.fixed >= 0) measured.latency = Topology::Seconds{fit.fixed * 1e-9};
    if (fit.per > 0) measured.bandwidth = 1e9 / fit.per;
    return measured;
}

// Nanoseconds per byte of a stage of the copy.
std::optional<double> perByte(const BenchResult& result, std::string_view metric) {
    const auto fit = fitAffine(points(result, "Phases", metric));
    return fit.valid && fit.per > 0 ? std::optional{fit.per} : std::nullopt;
}

Stages stagesOf(const BenchResult& result) {
    const auto rate = [](std::optional<double> per) { return per.transform([](double value) { return 1e9 / value; }); };
    return {rate(perByte(result, "Prepare:memory")), rate(perByte(result, "Transfer.In:bus"))};
}

// One session for both benches of the group, whatever it prints at its start.
Result runGroup() {
    Result measured;
    disableResultCallback();
    std::optional<double> busUp, busDown, busBoth;
    setCompleteCallback([&](const BenchResult& done) {
        if (done.name == "EdgeUpload")
            measured.upload = fitted(done);
        else if (done.name == "EdgeUploadWhole") {
            measured.uploadStages = stagesOf(done);
            busUp = perByte(done, "Transfer.In:bus");
        } else if (done.name == "EdgeDownload")
            measured.download = fitted(done);
        else if (done.name == "EdgeDownloadWhole") {
            measured.downloadStages = stagesOf(done);
            busDown = perByte(done, "Transfer.In:bus");
        } else
            busBoth = perByte(done, "Transfer.In:bus");
    });
    struct Reset {
        ~Reset() { resetCallbacks(); }
    } reset;
    runFiltered("Edges");
    if (busUp && busDown && busBoth)
        measured.independence = (*busUp + *busDown - *busBoth) / std::min(*busUp, *busDown);
    return measured;
}

}

Topology::Measured measure(NetTarget target) {
    using namespace Lattice::Benchmarks;
    const auto previous = currentNet();
    struct Restore {
        std::optional<NetTarget> target;
        ~Restore() {
            currentNet() = target;
            resetCallbacks();
        }
    } restore{previous};
    currentNet() = target;
    Topology::Measured measured;
    disableResultCallback();
    setCompleteCallback([&](const BenchResult& done) {
        if (done.name == "NetLinkSend") measured = fitted(done);
    });
    runFiltered("NetLink");
    return measured;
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
using Nodes::EdgeBench::Duplex;
using Nodes::EdgeBench::Sent;
using Nodes::EdgeBench::WholeDownload;
using Nodes::EdgeBench::WholeUpload;

BENCH_GROUP(Edges) {
    bench.config.sizes = {4 << 10, 64 << 10, 1 << 20, 16 << 20, 64 << 20};
    bench.config.samples = 5;
}

BENCH_GROUPED(Edges, EdgeUpload, Copy, "host memory to a GPU as Transfer does it; bytes") {
    bench.measure<Copy>([](Copy& fixture, Trace&) {
        auto operation = fixture.start(*fixture.input, fixture.gpuPool);
        fixture.wait(operation.completion());
        return fixture.layout.bytes;
    });
}

BENCH_GROUPED(Edges, EdgeUploadWhole, WholeUpload, "the same in one piece: its stages, memory and bus; bytes") {
    bench.measure<WholeUpload>([](WholeUpload& fixture, Trace& trace) {
        const auto started = Nodes::EdgeBench::Clock::now();
        auto operation = fixture.start(*fixture.input, fixture.gpuPool);
        fixture.wait(operation.completion());
        Nodes::EdgeBench::split(trace, started, operation.stats().hostCopyNanoseconds, fixture.layout.bytes);
        return fixture.layout.bytes;
    });
}

BENCH_GROUPED(Edges, EdgeDownload, Downloaded, "a GPU to host memory as Transfer does it; bytes") {
    bench.measure<Downloaded>([](Downloaded& fixture, Trace&) {
        auto operation = fixture.start(fixture.uploaded.result(), fixture.hostPool);
        fixture.wait(operation.completion());
        return fixture.layout.bytes;
    });
}

BENCH_GROUPED(Edges, EdgeDownloadWhole, WholeDownload, "the same in one piece: its stages, memory and bus; bytes") {
    bench.measure<WholeDownload>([](WholeDownload& fixture, Trace& trace) {
        const auto started = Nodes::EdgeBench::Clock::now();
        auto operation = fixture.start(fixture.uploaded.result(), fixture.hostPool);
        fixture.wait(operation.completion());
        Nodes::EdgeBench::split(trace, started, operation.stats().hostCopyNanoseconds, fixture.layout.bytes);
        return fixture.layout.bytes;
    });
}

BENCH_GROUPED(Edges, EdgeBothWays, Duplex, "both ways at once, bytes each") {
    bench.measure<Duplex>([](Duplex& fixture, Trace& trace) {
        const auto started = Nodes::EdgeBench::Clock::now();
        auto up = fixture.start(*fixture.input, fixture.gpuPool);
        auto down = fixture.start(fixture.uploaded.result(), fixture.hostPool);
        fixture.wait(up.completion());
        fixture.wait(down.completion());
        Nodes::EdgeBench::split(trace, started, up.stats().hostCopyNanoseconds + down.stats().hostCopyNanoseconds,
                                fixture.layout.bytes);
        return fixture.layout.bytes;
    });
}

BENCH_GROUP(NetLink) {
    bench.config.sizes = {64 << 10, 1 << 20, 8 << 20, 32 << 20};
    bench.config.samples = 5;
}

BENCH_GROUPED(NetLink, NetLinkSend, Sent, "host memory to another node as Transfer does it; bytes") {
    bench.measure<Sent>([](Sent& fixture, Trace&) {
        fixture.send();
        return fixture.layout.bytes;
    });
}
