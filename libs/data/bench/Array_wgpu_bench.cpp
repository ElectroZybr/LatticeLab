#ifdef DATA_GPU
#include <lbm-runner/Benchmarks.hpp>
#include <data/Array.hpp>
#include <data-cpu/Cpu.hpp>
#include <data-wgpu/Wgpu.hpp>
#include <transfer/BufferPool.hpp>
#include <transfer-cpu/Domain.hpp>
#include <transfer-wgpu/Transport.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <optional>
#include <thread>

namespace {
namespace Gpu = Transfer::Wgpu;
using Coordinate = std::array<float, 3>;
using Array = Data::Array<Coordinate>;
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Trace;

class Inline final : public ::Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> work) override {
        work();
        return true;
    }
};

::Wgpu::Device& device() {
    struct Context {
        ::Wgpu::Instance instance;
        ::Wgpu::Device value{instance};
        Context() { std::cout << "ArrayGpu adapter: " << instance.adapterName() << '\n'; }
    };
    static Context context;
    return context.value;
}

void wait(Gpu::Transport& transport, Async::Completion completion) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (completion.status() == Async::Completion::Status::Pending) {
        transport.serve();
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("Array GPU benchmark timeout");
        std::this_thread::yield();
    }
    completion.requireReady();
}

Transfer::Operation copy(Gpu::Transport& transport, const Transfer::Snapshot& snapshot, Transfer::BufferPool& pool) {
    auto destination = pool.acquire();
    if (!destination) throw std::runtime_error("Unexpected array benchmark backpressure");
    const Transfer::ByteRange all{0, snapshot.layout().bytes};
    return transport.start({snapshot, Transfer::Candidate{snapshot, std::move(*destination)},
                            Transfer::TransferMode::Full,
                            Transfer::RangeSet{snapshot.layout().bytes, std::span{&all, 1}}});
}

struct RoundTrip : Lattice::Fixture {
    static constexpr bool Reuse = true;
    explicit RoundTrip(size_t n)
        : host({1}, executor), array(Transfer::uniqueDataset(), n), gpu({2}, device()), gpuPool(gpu, Array::layout(n)),
          cpuPool(receiver, Array::layout(n)), transport(device()) {}
    ~RoundTrip() {
        array.close();
        host.close();
        transport.close();
        wait(transport, transport.drain());
    }
    Inline executor;
    Transfer::Cpu::Domain host;
    Transfer::Cpu::Provider receiver{{3}};
    Array array;
    Gpu::Provider gpu;
    Transfer::BufferPool gpuPool, cpuPool;
    Gpu::Transport transport;
};

template<bool Typed>
size_t roundtrip(RoundTrip& data, Trace& trace) {
    auto source = [&] {
        auto prepare = trace.span(Phase::Prepare);
        auto write = data.array.write(data.host);
        if (!write) throw std::runtime_error("Unexpected source backpressure");
        std::ranges::fill(Data::Cpu::write<Coordinate>(*write).values(), Coordinate{1, 2, 3});
        return data.array.publish(std::move(*write));
    }();
    auto upload = [&] {
        auto transfer = trace.span(Phase::TransferIn);
        auto operation = copy(data.transport, source, data.gpuPool);
        wait(data.transport, operation.completion());
        return operation;
    }();
    const auto resident = [&] {
        if constexpr (Typed) {
            auto read = upload.result().read();
            if (Data::Wgpu::read<Coordinate>(read).size() != data.array.size())
                throw std::runtime_error("Wrong GPU extent");
            return read.snapshot();
        } else {
            return upload.result();
        }
    }();
    auto download = [&] {
        auto transfer = trace.span(Phase::TransferOut);
        auto operation = copy(data.transport, resident, data.cpuPool);
        wait(data.transport, operation.completion());
        return operation;
    }();
    if (download.result().stamp() != source.stamp()) throw std::runtime_error("Roundtrip lost its version");
    if constexpr (Typed) {
        auto read = download.result().read();
        auto values = Data::Cpu::read<Coordinate>(read).values();
        if (values.front() != Coordinate{1, 2, 3} || values.back() != Coordinate{1, 2, 3})
            throw std::runtime_error("Wrong typed GPU roundtrip values");
        return values.size_bytes();
    } else {
        auto read = download.result().read();
        const auto values =
            Data::Cpu::Array<const Coordinate>::fromBytes(Transfer::Cpu::map(read), read.storage().layout().schema)
                .values();
        if (values.front() != Coordinate{1, 2, 3} || values.back() != Coordinate{1, 2, 3})
            throw std::runtime_error("Wrong raw GPU roundtrip values");
        return values.size_bytes();
    }
}

struct Resident : RoundTrip {
    explicit Resident(size_t n) : RoundTrip(n) {
        auto write = array.write(host);
        std::ranges::fill(Data::Cpu::write<Coordinate>(*write).values(), Coordinate{1, 2, 3});
        auto operation = copy(transport, array.publish(std::move(*write)), gpuPool);
        wait(transport, operation.completion());
        snapshot.emplace(operation.result());
        read.emplace(snapshot->read());
        native = &Data::Wgpu::read<Coordinate>(*read).buffer();
    }
    std::optional<Transfer::Snapshot> snapshot;
    std::optional<Transfer::ReadLease> read;
    const ::Wgpu::Buffer* native{};
};
} // namespace

BENCH_GROUP(ArrayGpu) {
    bench.config.sizes = {1, 1'000, 100'000, 1'000'000};
    bench.config.samples = 15;
}

BENCH_GROUPED(ArrayGpu, RoundtripTyped, RoundTrip, "typed coordinates CPU-GPU-CPU; includes submit/progress/map") {
    bench.measure<RoundTrip>([](RoundTrip& data, Trace& trace) { return roundtrip<true>(data, trace); });
}
BENCH_GROUPED(ArrayGpu, RoundtripRaw, RoundTrip, "same pools and transfers without typed GPU access; control") {
    bench.measure<RoundTrip>([](RoundTrip& data, Trace& trace) { return roundtrip<false>(data, trace); });
}
BENCH_GROUPED(ArrayGpu, NativeRaw, Resident, "borrow an already resident native buffer; no transfer") {
    bench.measure<Resident>([](Resident& data) { return data.native->native(); });
}
BENCH_GROUPED(ArrayGpu, NativeTyped, Resident, "borrow the typed GPU view from a lease; no transfer") {
    bench.measure<Resident>([](Resident& data) { return Data::Wgpu::read<Coordinate>(*data.read).buffer().native(); });
}
BENCH_GROUPED(ArrayGpu, AcquireGpu, Resident, "validate and pin a typed GPU read from a snapshot; no transfer") {
    bench.measure<Resident>([](Resident& data) {
        auto read = data.snapshot->read();
        return Data::Wgpu::read<Coordinate>(read).size();
    });
}
#endif
