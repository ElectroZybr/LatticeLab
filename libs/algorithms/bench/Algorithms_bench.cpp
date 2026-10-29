#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <algorithmscpu/Operations.hpp>
#include <data/Array.hpp>
#include <tasks/Workers.hpp>
#include <cmath>
#include <numeric>
#include <vector>

// Reduce and scan of floats against the standard sequential algorithms; the CPU variants
// run on Tasks::Workers threads of the shared bench pool, blocks of 4096 elements.
namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;

/// Input and result: the values, and after a step the scanned values and the total.
struct Floats {
    std::vector<float> values;
    float total{};
};

/// Groupings differ between the variants: equal up to float rounding of a sum.
bool near(const Floats& expected, const Floats& actual) {
    auto close = [](float a, float b) { return std::abs(a - b) <= 1e-5f * (std::abs(a) + std::abs(b)) + 1e-6f; };
    if (expected.values.size() != actual.values.size() || !close(expected.total, actual.total)) return false;
    for (size_t i = 0; i < expected.values.size(); ++i)
        if (!close(expected.values[i], actual.values[i])) return false;
    return true;
}

Floats generate(size_t n) {
    Floats input{std::vector<float>(n)};
    for (size_t i = 0; i < n; ++i) input.values[i] = float(i % 97) * 0.25f;
    return input;
}

struct Plain : Lattice::Fixture {
    using Input = Floats;
    static constexpr bool Reuse = true;
    explicit Plain(const Input& input) : in(input.values), out(in.size()) {}
    std::vector<float> in, out;
    float total{};
};

/// The same input as a published array version; each step publishes a new output version.
struct Resources : Lattice::Fixture {
    using Input = Floats;
    static constexpr bool Reuse = true;
    explicit Resources(const Input& input)
        : in({91, 1}, host, input.values.size()), out({91, 2}, host, input.values.size()), total({91, 3}, host, 1) {
        auto write = in.tryWrite();
        std::ranges::copy(input.values, write->values().begin());
        snapshot = write->publish();
    }
    Transfer::Cpu::Provider host{{1}};
    Data::Array<float> in, out, total;
    std::optional<Transfer::Snapshot> snapshot;
};

template<class Operation>
void execute(Resources& d, Data::Array<float>& output, const Operation& operation, Run& run) {
    auto execute = run.trace().span(Phase::Execute);
    if (Algorithms::Cpu::tryExecute(Tasks::benchPool(), run.value<Tasks::Workers>(), output.source(), operation)
            .status != Parallel::Cpu::Status::Published)
        throw std::runtime_error("operation did not publish");
}
}
BENCH_GROUP(Algorithms) { bench.config.sizes = {1'000, 100'000, 1'000'000, 10'000'000}; }

BENCH_WORK(Algorithms, Reduce, Floats, "sum of N floats") {
    work.input(generate);
    work.check(near);
    work.reference("accumulate");
}
BENCH_IMPLEMENTATION(Algorithms, Reduce, "accumulate", Plain) {
    impl.output([](Plain& d) { return Floats{{}, d.total}; });
    impl.measure([](Plain& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        return d.total = std::accumulate(d.in.begin(), d.in.end(), 0.f);
    });
}
BENCH_IMPLEMENTATION(Algorithms, Reduce, "cpu", Plain) {
    impl.axis<Tasks::Workers>();
    impl.output([](Plain& d) { return Floats{{}, d.total}; });
    impl.measure([](Plain& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        return d.total = Algorithms::Cpu::reduce(Tasks::benchPool(), run.value<Tasks::Workers>(),
                                                 std::span<const float>{d.in}, 0.f, std::plus<>{});
    });
}

BENCH_IMPLEMENTATION(Algorithms, Reduce, "operation", Resources) {
    impl.axis<Tasks::Workers>();
    impl.output([](Resources& d) { return Floats{{}, d.total.tryRead()->values()[0]}; });
    impl.measure([](Resources& d, Run& run) {
        execute(d, d.total, Algorithms::reduce<float>(*d.snapshot, d.total.source().dataset()), run);
    });
}

BENCH_WORK(Algorithms, Scan, Floats, "exclusive prefix sum of N floats") {
    work.input(generate);
    work.check(near);
    work.reference("std");
}
BENCH_IMPLEMENTATION(Algorithms, Scan, "std", Plain) {
    impl.output([](Plain& d) { return Floats{d.out, d.total}; });
    impl.measure([](Plain& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        std::exclusive_scan(d.in.begin(), d.in.end(), d.out.begin(), 0.f);
        return d.total = d.out.back() + d.in.back();
    });
}
BENCH_IMPLEMENTATION(Algorithms, Scan, "cpu", Plain) {
    impl.axis<Tasks::Workers>();
    impl.output([](Plain& d) { return Floats{d.out, d.total}; });
    impl.measure([](Plain& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        return d.total = Algorithms::Cpu::exclusiveScan(Tasks::benchPool(), run.value<Tasks::Workers>(),
                                                        std::span<const float>{d.in}, std::span<float>{d.out}, 0.f,
                                                        std::plus<>{});
    });
}
BENCH_IMPLEMENTATION(Algorithms, Scan, "operation", Resources) {
    impl.axis<Tasks::Workers>();
    impl.output([](Resources& d) {
        auto read = d.out.tryRead();
        const auto values = read->values();
        const auto in = d.in.tryRead()->values();
        return Floats{{values.begin(), values.end()}, values.back() + in.back()};
    });
    impl.measure([](Resources& d, Run& run) {
        execute(d, d.out, Algorithms::scan<float>(*d.snapshot, d.out.source().dataset()), run);
    });
}
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
