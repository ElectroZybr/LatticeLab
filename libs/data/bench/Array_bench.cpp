#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <data/Array.hpp>
#include <data/ArrayInput.hpp>
#include <transfercpu/Domain.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <stdexcept>

namespace {

using Coordinate = std::array<float, 3>;
using Array = Data::Array<Coordinate>;
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Trace;

struct ArrayInput { size_t count; };

class Inline final : public ::Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> work) override {
        work();
        return true;
    }
};

/// Every variant reads the same layout/values. Acquisition is outside the traversal;
/// there are no per-element calls through Transfer or ArrayView.
struct Resident : Lattice::Fixture {
    using Input = ArrayInput;
    static constexpr bool Reuse = true;

    explicit Resident(const Input& parameters) : array({52, 1}, host, parameters.count) {
        auto write = array.tryWrite();
        auto values = write->values();
        for (size_t i = 0; i < values.size(); ++i) values[i] = {float(i % 17), 2, 3};
        snapshot.emplace(write->publish());
        read.emplace(snapshot->read());
        typed = array.tryRead();
        delivered = input.tryRead();
        raw = typed->values();
    }
    ~Resident() {
        delivered.reset();
        input.close();
        if (!input.idle()) std::terminate();
        consumer.close();
    }

    ::Transfer::Cpu::Provider host{{1}};
    Array array;
    Inline executor;
    ::Transfer::Cpu::Domain consumer{{1}, executor};
    Data::ArrayInput<Coordinate> input{array, consumer};
    std::optional<::Transfer::Snapshot> snapshot;
    std::optional<::Transfer::ReadLease> read;
    std::optional<Array::Read> typed;
    std::optional<Array::Read> delivered;
    std::span<const Coordinate> raw;
};

double sum(std::span<const Coordinate> values) {
    double total = 0;
    for (const auto& p : values) total += p[0] + p[1] + p[2];
    return total;
}

struct Publisher : Lattice::Fixture {
    static constexpr bool Reuse = true;
    explicit Publisher(size_t n) : array({52, 2}, host, n) {}
    ::Transfer::Cpu::Provider host{{1}};
    Array array;
};

template<bool Typed>
uint64_t publish(Publisher& data, Trace& trace) {
    using Write = std::conditional_t<Typed, Array::Write, ::Transfer::Source::Write>;
    std::optional<Write> write;
    {
        auto prepare = trace.span(Phase::Prepare);
        if constexpr (Typed)
            write = data.array.tryWrite();
        else
            write = data.array.source().tryWrite();
        if (!write) throw std::runtime_error("Unexpected backpressure in a single-writer benchmark");
        auto values = [&] {
            if constexpr (Typed)
                return write->values();
            else
                return Data::ArrayView<Coordinate>::fromBytes(::Transfer::Cpu::map(*write),
                                                              write->lease().storage().layout().schema)
                    .values();
        }();
        std::ranges::fill(values, Coordinate{1, 2, 3});
    }
    auto issue = trace.span(Phase::Issue);
    return write->publish().stamp().version.revision;
}

}

BENCH_GROUP(ArrayAccess) {
    bench.config.sizes = {0, 1, 1'000, 100'000, 1'000'000};
    bench.config.samples = 15;
}

BENCH_WORK(ArrayAccess, Traverse, ArrayInput, "sum coordinates after acquiring local access") {
    work.input([](size_t n) { return ArrayInput{n}; });
}

BENCH_IMPLEMENTATION(ArrayAccess, Traverse, "span", Resident) {
    impl.measure([](Resident& data) { return sum(data.raw); });
}

BENCH_IMPLEMENTATION(ArrayAccess, Traverse, "view", Resident) {
    impl.measure([](Resident& data) {
        const Data::ArrayView<const Coordinate> view{data.raw};
        return sum(view.values());
    });
}

BENCH_IMPLEMENTATION(ArrayAccess, Traverse, "array", Resident) {
    impl.measure([](Resident& data) { return sum(data.typed->values()); });
}

BENCH_IMPLEMENTATION(ArrayAccess, Traverse, "input", Resident) {
    impl.measure([](Resident& data) { return sum(data.delivered->values()); });
}

BENCH_WORK(ArrayAccess, Acquire, ArrayInput, "acquire local access without traversing the array") {
    work.input([](size_t n) { return ArrayInput{n}; });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "span", Resident) {
    impl.measure([](Resident& data) { return std::span<const Coordinate>{data.raw.data(), data.raw.size()}; });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "view", Resident) {
    impl.measure([](Resident& data) { return Data::ArrayView<const Coordinate>{data.raw}.values(); });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "lease", Resident) {
    impl.measure([](Resident& data) {
        return Data::ArrayView<const Coordinate>::fromBytes(::Transfer::Cpu::map(*data.read),
                                                            data.read->storage().layout().schema)
            .values();
    });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "array", Resident) {
    impl.measure([](Resident& data) { return data.typed->values(); });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "snapshot", Resident) {
    impl.measure([](Resident& data) {
        Array::Read read{data.snapshot->read()};
        // Return only identity/extent: the temporary lease is gone when this call returns.
        const auto values = read.values();
        return std::pair{reinterpret_cast<uintptr_t>(values.data()), values.size()};
    });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "input", Resident) {
    impl.measure([](Resident& data) {
        auto read = data.input.tryRead();
        const auto values = read->values();
        return std::pair{reinterpret_cast<uintptr_t>(values.data()), values.size()};
    });
}

BENCH_GROUPED(ArrayAccess, Publish, Publisher, "prepare reusable CPU storage and publish; phases measured separately") {
    bench.measure<Publisher>([](Publisher& data, Trace& trace) { return publish<true>(data, trace); });
}

BENCH_GROUPED(ArrayAccess, PublishRaw, Publisher,
              "same resource and fill through Source directly; publication control") {
    bench.measure<Publisher>([](Publisher& data, Trace& trace) { return publish<false>(data, trace); });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
