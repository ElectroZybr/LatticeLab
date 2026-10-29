#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <parallelcpu/Execute.hpp>
#include <data/Array.hpp>
#include <algorithm>
#include <array>

namespace {
using Array = Data::Array<float>;
struct SumSize { size_t count; };
struct SumKernel {
    std::span<const float> a, b;
    std::span<float> c;
    void operator()(size_t begin, size_t end) const {
        for (size_t i = begin; i < end; ++i) c[i] = a[i] + b[i];
    }
};
struct OperationData : Lattice::Fixture {
    using Input = SumSize;
    static constexpr bool Reuse = true;
    explicit OperationData(Input size)
        : a(Transfer::uniqueDataset(), host, size.count), b(Transfer::uniqueDataset(), host, size.count),
          c(Transfer::uniqueDataset(), host, size.count), raw(size.count),
          inputs{Parallel::Dependency{fill(a, 1), Parallel::Region::whole(size.count)},
                 Parallel::Dependency{fill(b, 2), Parallel::Region::whole(size.count)}},
          output(
              Parallel::Access::write(c.source().dataset(), c.layout().schema, Parallel::Region::whole(size.count))) {
        auto ar = a.tryRead(), br = b.tryRead();
        av = ar->values();
        bv = br->values();
        if (size.count) {
            std::array writes{Parallel::Access::write(c.source().dataset(), c.layout().schema,
                                                      Parallel::Region::range(size.count, 0, size.count))};
            Parallel::validateConcurrentWrites(writes);
        }
    }
    static Transfer::Snapshot fill(Array& a, float v) {
        auto write = a.tryWrite();
        std::ranges::fill(write->values(), v);
        return write->publish();
    }
    auto bind(std::span<const Transfer::ReadLease> reads, Transfer::WriteLease& write) {
        auto lhs = Data::Cpu::ArrayAccess<float>::read(reads[0]).values();
        auto rhs = Data::Cpu::ArrayAccess<float>::read(reads[1]).values();
        auto result = Data::Cpu::ArrayAccess<float>::write(write).values();
        if (lhs.size() != rhs.size() || lhs.size() != result.size()) throw std::runtime_error("shape mismatch");
        return SumKernel{lhs, rhs, result};
    }
    Transfer::Cpu::Provider host{{1}};
    Array a, b, c;
    Tasks::Pool pool{4};
    std::vector<float> raw;
    std::array<Parallel::Dependency, 2> inputs;
    Parallel::Access output;
    std::span<const float> av, bv;
};
}
BENCH_GROUP(Operation) {
    bench.config.sizes = {0, 1, 1'000, 100'000, 1'000'000};
    bench.config.samples = 15;
}
BENCH_WORK(Operation, SumOperation, SumSize, "C=A+B: direct loop, same Tasks pool, full access/execute/publish") {
    work.input([](size_t n) { return SumSize{n}; });
}
BENCH_IMPLEMENTATION(Operation, SumOperation, "direct", OperationData) {
    impl.measure([](OperationData& d) {
        SumKernel{d.av, d.bv, d.raw}(0, d.raw.size());
        return d.raw.empty() ? 0.f : d.raw.back();
    });
}
BENCH_IMPLEMENTATION(Operation, SumOperation, "tasks4", OperationData) {
    impl.measure([](OperationData& d) {
        d.pool.forPartitions(d.raw.size(), 4, SumKernel{d.av, d.bv, d.raw});
        return d.raw.empty() ? 0.f : d.raw.back();
    });
}
BENCH_IMPLEMENTATION(Operation, SumOperation, "execute1", OperationData) {
    impl.measure([](OperationData& d) {
        auto result = Parallel::Cpu::tryExecute(d.pool, 1, d.c.source(), d.output, d.inputs,
                                                [&](auto reads, auto& write) { return d.bind(reads, write); });
        return result.snapshot->stamp().version.revision;
    });
}
BENCH_IMPLEMENTATION(Operation, SumOperation, "execute4", OperationData) {
    impl.measure([](OperationData& d) {
        auto result = Parallel::Cpu::tryExecute(d.pool, 4, d.c.source(), d.output, d.inputs,
                                                [&](auto reads, auto& write) { return d.bind(reads, write); });
        return result.snapshot->stamp().version.revision;
    });
}
BENCH_WORK(Operation, AcquireOperation, SumSize,
           "exact read leases, private write acquisition and native binding; no kernel/publication") {
    work.input([](size_t n) { return SumSize{n}; });
}
BENCH_IMPLEMENTATION(Operation, AcquireOperation, "native", OperationData) {
    impl.measure([](OperationData& d) {
        std::array leases{std::move(*d.inputs[0].tryAcquire()), std::move(*d.inputs[1].tryAcquire())};
        auto write = d.c.tryWrite();
        auto a = Data::Cpu::ArrayAccess<float>::read(leases[0]);
        auto b = Data::Cpu::ArrayAccess<float>::read(leases[1]);
        auto c = write->view();
        return a.size() + b.size() + c.size();
    });
}
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
