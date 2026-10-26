#ifdef TRANSFER_GPU
#include <transfer/Transfer.hpp>
#include <transfercpu/Storage.hpp>
#include <transferwgpu/Storage.hpp>
#include <transferwgpu/Transport.hpp>
#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <chrono>
#include <algorithm>
#include <thread>

namespace {
namespace Gpu = Transfer::Wgpu;
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Trace;
::Wgpu::Device& gpuDevice() {
    static ::Wgpu::Instance instance;
    static ::Wgpu::Device device{instance};
    return device;
}
struct RoundTrip : Lattice::Fixture {
    explicit RoundTrip(std::size_t n)
        : host({1}), receiver({3}), gpu({2}, gpuDevice()), source({7, 1}, host, {n, 64, 1}), gpuPool(gpu, {n, 64, 1}),
          cpuPool(receiver, {n, 64, 1}), transport(gpuDevice()) {}
    Transfer::Cpu::Provider host, receiver;
    Gpu::Provider gpu;
    Transfer::Source source;
    Transfer::BufferPool gpuPool, cpuPool;
    Gpu::Transport transport;
};

void wait(RoundTrip& fixture, Transfer::Completion completion) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (completion.status() == Transfer::Completion::Status::Pending) {
        fixture.transport.progress();
        if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("GPU benchmark timeout");
        std::this_thread::yield();
    }
    completion.requireReady();
}
Transfer::Operation start(RoundTrip& fixture, const Transfer::Snapshot& source, Transfer::BufferPool& pool) {
    auto destination = pool.tryAcquire();
    if (!destination) throw std::runtime_error("Unexpected benchmark pool pressure");
    const Transfer::ByteRange all{0, source.layout().bytes};
    return fixture.transport.start({source, Transfer::Candidate{source, std::move(*destination)},
                                    Transfer::TransferMode::Full,
                                    Transfer::RangeSet{source.layout().bytes, std::span{&all, 1}}});
}
}
BENCH_GROUP(TransferGpu) { bench.config.sizes = {1'000, 10'000, 100'000, 1'000'000}; }
BENCH_GROUPED(TransferGpu, CpuGpuCpu, RoundTrip, "bounded CPU-GPU-CPU roundtrip; host end-to-end including progress") {
    bench.measure<RoundTrip>([](RoundTrip& fixture, Trace& trace) {
        std::optional<Transfer::Snapshot> input;
        {
            auto prepare = trace.span(Phase::Prepare);
            auto write = fixture.source.tryWrite();
            if (!write) throw std::runtime_error("Unexpected source pressure");
            std::ranges::fill(Transfer::Cpu::map(*write), std::byte{7});
            input = write->publish();
        }
        auto upload = [&] {
            auto transfer = trace.span(Phase::TransferIn);
            auto operation = start(fixture, *input, fixture.gpuPool);
            wait(fixture, operation.completion());
            return operation;
        }();
        auto download = [&] {
            auto transfer = trace.span(Phase::TransferOut);
            auto operation = start(fixture, upload.result(), fixture.cpuPool);
            wait(fixture, operation.completion());
            return operation;
        }();
        auto read = download.result().read();
        auto bytes = Transfer::Cpu::map(read);
        if (bytes.front() != std::byte{7} || bytes.back() != std::byte{7}) throw std::runtime_error("Bad roundtrip");
        return bytes.size();
    });
}
#endif
