#ifdef DATA_GPU
#include <lbm-runner/Benchmarks.hpp>
#include <datawgpu/Array.hpp>
#include <transferwgpu/Transport.hpp>
#include <transfer/BufferPool.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <optional>
#include <iostream>
#include <thread>

namespace {
namespace Gpu = Transfer::Wgpu;
using Coordinate = std::array<float, 3>;
using Array = Data::Array<Coordinate>;
using GpuArray = Data::Wgpu::Array<Coordinate>;
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Trace;

::Wgpu::Device& device() {
    struct Context {
        ::Wgpu::Instance instance;
        ::Wgpu::Device value{instance};
        Context() { std::cout << "ArrayGpu adapter: " << instance.adapterName() << '\n'; }
    };
    static Context context;
    return context.value;
}

void wait(Gpu::Transport& transport, Transfer::Completion completion) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (completion.status() == Transfer::Completion::Status::Pending) {
        transport.progress();
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("Array GPU benchmark timeout");
        std::this_thread::yield();
    }
    completion.requireReady();
}

Transfer::Operation copy(Gpu::Transport& transport, const Transfer::Snapshot& snapshot, Transfer::BufferPool& pool) {
    auto destination = pool.tryAcquire();
    if (!destination) throw std::runtime_error("Unexpected array benchmark backpressure");
    const Transfer::ByteRange all{0, snapshot.layout().bytes};
    return transport.start({snapshot, Transfer::Candidate{snapshot, std::move(*destination)},
                            Transfer::TransferMode::Full,
                            Transfer::RangeSet{snapshot.layout().bytes, std::span{&all, 1}}});
}

struct RoundTrip : Lattice::Fixture {
    static constexpr bool Reuse = true;
    explicit RoundTrip(size_t n)
        : array(Transfer::uniqueDataset(), host, n), gpu({2}, device()), gpuPool(gpu, Array::layout(n)),
          cpuPool(receiver, Array::layout(n)), transport(device()) {}
    ~RoundTrip() {
        transport.close();
        wait(transport, transport.drain());
    }
    Transfer::Cpu::Provider host{{1}}, receiver{{3}};
    Array array;
    Gpu::Provider gpu;
    Transfer::BufferPool gpuPool, cpuPool;
    Gpu::Transport transport;
};

template<bool Typed>
size_t roundtrip(RoundTrip& data, Trace& trace) {
    auto source = [&] {
        auto prepare = trace.span(Phase::Prepare);
        auto write = data.array.tryWrite();
        if (!write) throw std::runtime_error("Unexpected source backpressure");
        std::ranges::fill(write->values(), Coordinate{1, 2, 3});
        return write->publish();
    }();
    auto upload = [&] {
        auto transfer = trace.span(Phase::TransferIn);
        auto operation = copy(data.transport, source, data.gpuPool);
        wait(data.transport, operation.completion());
        return operation;
    }();
    const auto resident = [&] {
        if constexpr (Typed) {
            GpuArray::Read read{upload.result().read()};
            if (read.view().size() != data.array.size()) throw std::runtime_error("Wrong GPU extent");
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
        Array::Read read{download.result().read()};
        auto values = read.values();
        if (values.front() != Coordinate{1, 2, 3} || values.back() != Coordinate{1, 2, 3})
            throw std::runtime_error("Wrong typed GPU roundtrip values");
        return values.size_bytes();
    } else {
        auto read = download.result().read();
        const auto values =
            Data::ArrayView<const Coordinate>::fromBytes(Transfer::Cpu::map(read), read.storage().layout().schema)
                .values();
        if (values.front() != Coordinate{1, 2, 3} || values.back() != Coordinate{1, 2, 3})
            throw std::runtime_error("Wrong raw GPU roundtrip values");
        return values.size_bytes();
    }
}

struct Resident : RoundTrip {
    explicit Resident(size_t n) : RoundTrip(n) {
        auto write = array.tryWrite();
        std::ranges::fill(write->values(), Coordinate{1, 2, 3});
        auto operation = copy(transport, write->publish(), gpuPool);
        wait(transport, operation.completion());
        snapshot.emplace(operation.result());
        read.emplace(snapshot->read());
        native = &read->view().buffer();
    }
    std::optional<Transfer::Snapshot> snapshot;
    std::optional<GpuArray::Read> read;
    const ::Wgpu::Buffer* native{};
};
}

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
BENCH_GROUPED(ArrayGpu, NativeTyped, Resident, "borrow the cached typed GPU view; no transfer") {
    bench.measure<Resident>([](Resident& data) { return data.read->view().buffer().native(); });
}
BENCH_GROUPED(ArrayGpu, AcquireGpu, Resident, "validate and pin a typed GPU read from a snapshot; no transfer") {
    bench.measure<Resident>([](Resident& data) {
        GpuArray::Read read{data.snapshot->read()};
        return read.view().size();
    });
}
#endif
