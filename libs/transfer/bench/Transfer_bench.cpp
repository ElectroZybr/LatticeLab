#include <transfer/Transfer.hpp>
#include <transfercpu/Storage.hpp>
#include <transfercpu/Transport.hpp>
#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <algorithm>
#include <stdexcept>

namespace {
using namespace Transfer;
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Trace;
struct Ranges : Lattice::Fixture {
    explicit Ranges(std::size_t n) : extent(n * 16) {
        // Reverse order, pairs of adjacent dirty regions separated by clean bytes.
        for (std::size_t i = n; i != 0; --i) input.push_back({(i - 1) * 16, i % 2 ? 16u : 8u});
    }
    std::uint64_t extent;
    std::vector<ByteRange> input;
};

struct Resident : Lattice::Fixture {
    explicit Resident(std::size_t n) : source({1, 1}), replica({1, 1}, {1}), snapshot(source.publish(initial(n))) {
        replica.publish(snapshot);
    }
    static WriteLease initial(std::size_t n) {
        auto write = Cpu::allocate({1}, {n, 64});
        std::ranges::fill(Cpu::map(write), std::byte{});
        return write;
    }
    Source source;
    Replica replica;
    Snapshot snapshot;
};
}
BENCH_GROUP(TransferCore) { bench.config.sizes = {1'000, 10'000, 100'000, 1'000'000}; }
BENCH_GROUPED(TransferCore, NormalizeRanges, Ranges, "sort and coalesce N dirty byte regions") {
    bench.measure<Ranges>([](Ranges& values, Trace& trace) {
        auto execute = trace.span(Phase::Execute);
        return Transfer::RangeSet{values.extent, values.input}.bytes();
    });
}
BENCH_GROUPED(TransferCore, AliasRead, Resident, "read an existing N-byte replica without copying payload") {
    bench.measure<Resident>([](Resident& values, Trace& trace) {
        auto issue = trace.span(Phase::Issue);
        auto read = values.replica.tryRead();
        return Transfer::Cpu::map(*read).size();
    });
}
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }

namespace {
class Immediate : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

struct Flow : Lattice::Fixture {
    Flow(std::size_t n, bool copy)
        : host({1}), destination(copy ? Transfer::DomainId{2} : Transfer::DomainId{1}),
          source({2, 1}, host, {n, 64, 1}), link(source, destination, transport, executor) {}
    Transfer::Cpu::Provider host, destination;
    Transfer::Source source;
    Transfer::Cpu::Transport transport;
    Immediate executor;
    Transfer::Link link;
};

struct AliasFlow : Flow {
    explicit AliasFlow(std::size_t n) : Flow(n, false) {}
};

struct CopyFlow : Flow {
    explicit CopyFlow(std::size_t n) : Flow(n, true) {}
};

std::size_t step(Flow& flow, Trace& trace) {
    auto write = flow.source.tryWrite();
    if (!write) throw std::runtime_error("Unexpected backpressure in single-consumer benchmark");
    {
        auto prepare = trace.span(Phase::Prepare);
        std::ranges::fill(Transfer::Cpu::map(*write), std::byte{7});
    }
    {
        auto transfer = trace.span(Phase::TransferIn);
        write->publish();
    }
    auto complete = trace.span(Phase::Complete);
    auto read = flow.link.tryRead();
    return Transfer::Cpu::map(*read).size();
}
}
BENCH_GROUP(TransferFlow) { bench.config.sizes = {1'000, 10'000, 100'000, 1'000'000}; }
BENCH_GROUPED(TransferFlow, PooledAlias, AliasFlow, "fill, publish and read a reusable same-domain buffer") {
    bench.measure<AliasFlow>([](AliasFlow& flow, Trace& trace) { return step(flow, trace); });
}
BENCH_GROUPED(TransferFlow, PooledCopy, CopyFlow, "fill, publish, copy to another CPU domain and read; bounded pools") {
    bench.measure<CopyFlow>([](CopyFlow& flow, Trace& trace) { return step(flow, trace); });
}

// Cost of the model on a hot path: one exchange per step between two CPU domains,
// from a thin halo to a large block. memcpy is the floor; the Link variants add
// versions, leases, pools and delivery on top of the same copy.
namespace {
using Lattice::Benchmarks::Run;
struct StepInput { std::size_t bytes; };

struct Plain : Lattice::Fixture {
    using Input = StepInput;
    static constexpr bool Reuse = true;
    explicit Plain(const Input& input) : from(input.bytes), to(input.bytes) {}
    std::vector<std::byte> from, to;
};

struct Linked : Lattice::Fixture {
    using Input = StepInput;
    static constexpr bool Reuse = true;
    explicit Linked(const Input& input)
        : source({3, 1}, host, {input.bytes, 64, 1}), link(source, destination, transport, executor) {}
    ~Linked() { link.close(); }
    Transfer::Cpu::Provider host{{1}}, destination{{2}};
    Transfer::Source source;
    Transfer::Cpu::Transport transport;
    Immediate executor;
    Transfer::Link link;
};

Transfer::Snapshot fill(Linked& data, Trace& trace) {
    auto write = data.source.tryWrite();
    if (!write) throw std::runtime_error("Unexpected backpressure in single-consumer benchmark");
    {
        auto prepare = trace.span(Phase::Prepare);
        std::ranges::fill(Transfer::Cpu::map(*write), std::byte{7});
    }
    auto issue = trace.span(Phase::Issue);
    return write->publish();
}
}
BENCH_GROUP(TransferStep) { bench.config.sizes = {64, 1'024, 16'384, 262'144, 4'194'304}; }
BENCH_WORK(TransferStep, Exchange, StepInput, "fill N bytes and make them readable in another CPU domain") {
    work.input([](std::size_t n) { return StepInput{n}; });
}
BENCH_IMPLEMENTATION(TransferStep, Exchange, "memcpy", Plain) {
    impl.measure([](Plain& data, Run& run) {
        auto& trace = run.trace();
        {
            auto prepare = trace.span(Phase::Prepare);
            std::ranges::fill(data.from, std::byte{7});
        }
        auto transfer = trace.span(Phase::TransferIn);
        std::ranges::copy(data.from, data.to.begin());
        return data.to.size();
    });
}
BENCH_IMPLEMENTATION(TransferStep, Exchange, "latest", Linked) {
    impl.measure([](Linked& data, Run& run) {
        auto& trace = run.trace();
        fill(data, trace);
        auto complete = trace.span(Phase::Complete);
        return Transfer::Cpu::map(*data.link.tryRead()).size();
    });
}
BENCH_IMPLEMENTATION(TransferStep, Exchange, "exact", Linked) {
    impl.measure([](Linked& data, Run& run) {
        auto& trace = run.trace();
        auto snapshot = fill(data, trace);
        auto complete = trace.span(Phase::Complete);
        auto request = data.link.request(snapshot);
        return Transfer::Cpu::map(request.read()).size();
    });
}
