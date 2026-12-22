#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <data/Array.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Input.hpp>
#include <transfer-cpu/Domain.hpp>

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

struct Resident : Lattice::Fixture {
    using Input = ArrayInput;
    static constexpr bool Reuse = true;

    explicit Resident(const Input& parameters) : array({52, 1}, parameters.count) {
        auto write = array.write(host);
        auto values = Data::Cpu::write<Coordinate>(*write).values();
        for (size_t i = 0; i < values.size(); ++i) values[i] = {float(i % 17), 2, 3};
        snapshot.emplace(array.publish(std::move(*write)));
        read.emplace(snapshot->read());
        typed = array.read();
        delivered = input.read();
        raw = Data::Cpu::read<Coordinate>(*typed).values();
    }
    ~Resident() {
        delivered.reset();
        input.close();
        if (!input.idle()) std::terminate();
        array.close();
        host.close();
    }

    Inline executor;
    ::Transfer::Cpu::Domain host{{1}, executor};
    Array array;
    Data::ArrayInput<Coordinate> input{array, host};
    std::optional<::Transfer::Snapshot> snapshot;
    std::optional<::Transfer::ReadLease> read;
    std::optional<::Transfer::ReadLease> typed;
    std::optional<::Transfer::ReadLease> delivered;
    std::span<const Coordinate> raw;
};

double sum(std::span<const Coordinate> values) {
    double total = 0;
    for (const auto& p : values) total += p[0] + p[1] + p[2];
    return total;
}

struct Publisher : Lattice::Fixture {
    static constexpr bool Reuse = true;
    explicit Publisher(size_t n) : array({52, 2}, n) {}
    ~Publisher() {
        array.close();
        host.close();
    }
    Inline executor;
    ::Transfer::Cpu::Domain host{{1}, executor};
    Array array;
};

template<bool Typed>
uint64_t publish(Publisher& data, Trace& trace) {
    std::optional<::Transfer::WriteLease> write;
    {
        auto prepare = trace.span(Phase::Prepare);
        write = Typed ? data.array.write(data.host) : data.array.versions().write(data.host);
        if (!write) throw std::runtime_error("Unexpected backpressure in a single-writer benchmark");
        auto values = [&] {
            if constexpr (Typed)
                return Data::Cpu::write<Coordinate>(*write).values();
            else
                return Data::Cpu::Array<Coordinate>::fromBytes(::Transfer::Cpu::map(*write),
                                                               write->storage().layout().schema)
                    .values();
        }();
        std::ranges::fill(values, Coordinate{1, 2, 3});
    }
    auto issue = trace.span(Phase::Issue);
    return Typed ? data.array.publish(std::move(*write)).stamp().version.revision
                 : data.array.versions().publish(std::move(*write)).stamp().version.revision;
}

} // namespace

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
        const Data::Cpu::Array<const Coordinate> view{data.raw};
        return sum(view.values());
    });
}

BENCH_IMPLEMENTATION(ArrayAccess, Traverse, "array", Resident) {
    impl.measure([](Resident& data) { return sum(Data::Cpu::read<Coordinate>(*data.typed).values()); });
}

BENCH_IMPLEMENTATION(ArrayAccess, Traverse, "input", Resident) {
    impl.measure([](Resident& data) { return sum(Data::Cpu::read<Coordinate>(*data.delivered).values()); });
}

BENCH_WORK(ArrayAccess, Acquire, ArrayInput, "acquire local access without traversing the array") {
    work.input([](size_t n) { return ArrayInput{n}; });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "span", Resident) {
    impl.measure([](Resident& data) { return std::span<const Coordinate>{data.raw.data(), data.raw.size()}; });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "view", Resident) {
    impl.measure([](Resident& data) { return Data::Cpu::Array<const Coordinate>{data.raw}.values(); });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "lease", Resident) {
    impl.measure([](Resident& data) {
        return Data::Cpu::Array<const Coordinate>::fromBytes(::Transfer::Cpu::map(*data.read),
                                                             data.read->storage().layout().schema)
            .values();
    });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "array", Resident) {
    impl.measure([](Resident& data) { return Data::Cpu::read<Coordinate>(*data.typed).values(); });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "snapshot", Resident) {
    impl.measure([](Resident& data) {
        auto read = data.snapshot->read();
        const auto values = Data::Cpu::read<Coordinate>(read).values();
        return std::pair{reinterpret_cast<uintptr_t>(values.data()), values.size()};
    });
}

BENCH_IMPLEMENTATION(ArrayAccess, Acquire, "input", Resident) {
    impl.measure([](Resident& data) {
        auto read = data.input.read();
        const auto values = Data::Cpu::read<Coordinate>(*read).values();
        return std::pair{reinterpret_cast<uintptr_t>(values.data()), values.size()};
    });
}

BENCH_GROUPED(ArrayAccess, Publish, Publisher, "prepare reusable CPU storage and publish; phases measured separately") {
    bench.measure<Publisher>([](Publisher& data, Trace& trace) { return publish<true>(data, trace); });
}

BENCH_GROUPED(ArrayAccess, PublishRaw, Publisher,
              "same resource and fill through Versions directly; publication control") {
    bench.measure<Publisher>([](Publisher& data, Trace& trace) { return publish<false>(data, trace); });
}

int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
