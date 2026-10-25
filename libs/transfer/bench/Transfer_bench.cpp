#include <transfer/Transfer.hpp>
#include <transfercpu/Storage.hpp>
#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <algorithm>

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
    explicit Resident(std::size_t n) : source({1, 1}), replica({1, 1}, {1}),
        snapshot(source.publish(initial(n))) { replica.publish(snapshot); }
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
