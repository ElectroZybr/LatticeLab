#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <algorithm>
#include <array>
#include <data/Array.hpp>
#include <data/Cpu.hpp>
#include <parallelcpu/Execute.hpp>
#include <transfercpu/Domain.hpp>

namespace {
using Array = Data::Array<float>;
struct SumSize { size_t count; };
class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};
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
        : a(Transfer::uniqueDataset(), size.count), b(Transfer::uniqueDataset(), size.count),
          c(Transfer::uniqueDataset(), size.count), raw(size.count),
          inputs{Parallel::Dependency{fill(a, host, 1), Parallel::Region::whole(size.count)},
                 Parallel::Dependency{fill(b, host, 2), Parallel::Region::whole(size.count)}},
          output(
              Parallel::Access::write(c.source().dataset(), c.layout().schema, Parallel::Region::whole(size.count))) {
        ar = a.read();
        br = b.read();
        av = Data::Cpu::read<float>(*ar).values();
        bv = Data::Cpu::read<float>(*br).values();
        if (size.count) {
            std::array writes{Parallel::Access::write(c.source().dataset(), c.layout().schema,
                                                      Parallel::Region::range(size.count, 0, size.count))};
            Parallel::validateConcurrentWrites(writes);
        }
    }
    static Transfer::Snapshot fill(Array& a, Transfer::DomainAPI& domain, float v) {
        auto write = a.write(domain);
        std::ranges::fill(Data::Cpu::write<float>(*write).values(), v);
        return a.publish(std::move(*write));
    }
    auto bind(std::span<const Transfer::ReadLease> reads, Transfer::WriteLease& write) {
        auto lhs = Data::Cpu::read<float>(reads[0]).values();
        auto rhs = Data::Cpu::read<float>(reads[1]).values();
        auto result = Data::Cpu::write<float>(write).values();
        if (lhs.size() != rhs.size() || lhs.size() != result.size()) throw std::runtime_error("shape mismatch");
        return SumKernel{lhs, rhs, result};
    }
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array a, b, c;
    Tasks::Pool pool{4};
    std::vector<float> raw;
    std::array<Parallel::Dependency, 2> inputs;
    Parallel::Access output;
    std::optional<Transfer::ReadLease> ar, br;
    std::span<const float> av, bv;
};
} // namespace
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
        auto result = Parallel::Cpu::execute(d.pool, 1, d.c.versions(), d.host, d.output, d.inputs,
                                             [&](auto reads, auto& write) { return d.bind(reads, write); });
        return result.snapshot->stamp().version.revision;
    });
}
BENCH_IMPLEMENTATION(Operation, SumOperation, "execute4", OperationData) {
    impl.measure([](OperationData& d) {
        auto result = Parallel::Cpu::execute(d.pool, 4, d.c.versions(), d.host, d.output, d.inputs,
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
        std::array leases{std::move(*d.inputs[0].acquire()), std::move(*d.inputs[1].acquire())};
        auto write = d.c.write(d.host);
        auto a = Data::Cpu::read<float>(leases[0]);
        auto b = Data::Cpu::read<float>(leases[1]);
        auto c = Data::Cpu::write<float>(*write);
        return a.size() + b.size() + c.size();
    });
}
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
