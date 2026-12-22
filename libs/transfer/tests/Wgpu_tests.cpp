#ifdef TRANSFER_GPU
#include <lattice-test/Tests.hpp>
#include <transfer/Transfer.hpp>
#include <transfer-cpu/Domain.hpp>
#include <transfer-cpu/Storage.hpp>
#include <transfer-wgpu/Domain.hpp>
#include <transfer-wgpu/Storage.hpp>
#include <transfer-wgpu/Transport.hpp>
#include <wgpu/CommandList.hpp>
#include <lattice-tools/Exception.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <thread>

namespace {
using namespace Transfer;
namespace Gpu = Transfer::Wgpu;
constexpr DatasetId Dataset{12, 34};
constexpr DomainId Host{1}, GpuDomain{2}, OtherHost{3}, OtherGpu{4};
struct Device {
    ::Wgpu::Instance instance;
    std::unique_ptr<::Wgpu::Device> device;
    Device() {
        try {
            device = std::make_unique<::Wgpu::Device>(instance);
        } catch (const std::exception& e) { SKIP(e.what()); }
    }
};

template<class Pump, class Ready>
void until(Pump pump, Ready ready) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!ready() && std::chrono::steady_clock::now() < deadline) {
        pump();
        std::this_thread::yield();
    }
    REQUIRE(ready(), "GPU event completed before timeout");
}
void done(Gpu::Transport& transport, Completion completion) {
    until([&] { transport.serve(); }, [&] { return completion.status() != Completion::Status::Pending; });
    completion.requireReady();
}
TransferJob full(const Snapshot& snapshot, WriteLease destination) {
    const ByteRange all{0, snapshot.layout().bytes};
    return {snapshot, Candidate{snapshot, std::move(destination)}, TransferMode::Full,
            RangeSet{snapshot.layout().bytes, std::span{&all, 1}}};
}
Snapshot send(Gpu::Transport& transport, const Snapshot& snapshot, StorageProviderAPI& destination) {
    auto operation = transport.start(full(snapshot, destination.allocate(snapshot.layout())));
    done(transport, operation.completion());
    return operation.result();
}
template<class F>
void rejects(F f) {
    try {
        f();
    } catch (const Lattice::ExceptionBase&) { return; }
    throw std::runtime_error("Expected WGPU adapter rejection");
}
class Inline : public ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

TEST(Transfer_gpu_roundtrip_padding_and_copy, Lattice::Fixture) {
    Device environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Cpu::Provider host{Host}, receiver{OtherHost};
        Gpu::Provider gpu{GpuDomain, device}, other{OtherGpu, device};
        Gpu::Transport transport{device};
        for (std::size_t bytes : {0, 1, 3, 4, 7, 16, 1025}) {
            Source source{Dataset};
            auto write = host.allocate({bytes, 1, 1});
            for (std::size_t i = 0; i != bytes; ++i) Cpu::map(write)[i] = std::byte(i % 251);
            auto input = source.publish(std::move(write));
            auto upload = transport.start(full(input, gpu.allocate(input.layout())));
            if (bytes)
                REQUIRE(upload.completion().status() == Completion::Status::Pending, "upload did not wait on host");
            done(transport, upload.completion());
            auto resident = upload.result();
            REQUIRE(resident.stamp() == input.stamp() && resident.domain() == GpuDomain);
            REQUIRE(resident.storage().allocationBytes() == Gpu::paddedBytes(bytes));
            auto copied = send(transport, resident, other);
            auto output = send(transport, copied, receiver);
            auto read = output.read();
            auto reference = input.read();
            REQUIRE(std::ranges::equal(Cpu::map(read), Cpu::map(reference)));
        }
        REQUIRE(device.pendingCallbacks() == 0);
        rejects([&] { BufferPool tooSmall{gpu, {31}, {.buffers = 1, .bytes = 31}}; });
        BufferPool pool{gpu, {31}, {.buffers = 2, .bytes = 32}};
        auto single = pool.acquire();
        REQUIRE(single && !pool.acquire() && pool.stats().bytes == 32 && pool.capacity() == 1);
        single.reset();
        transport.close();
        done(transport, transport.drain());
        REQUIRE(transport.stats().stagingBytes == 0);
    }
    REQUIRE(device.resources().size() == 0);
    REQUIRE(::Wgpu::errorCount() == errors && !device.callbackError());
}
TEST(Transfer_gpu_upload_in_chunks, Lattice::Fixture) {
    Device environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Cpu::Provider host{Host}, receiver{OtherHost};
        Gpu::Provider gpu{GpuDomain, device};
        // No pieces, a size not of whole words, a piece of one word, across and beyond the data.
        for (std::uint64_t chunk : {0, 3, 4, 7, 16, 67, 1024})
            for (std::size_t bytes : {1, 4, 16, 67, 68, 1025}) {
                Gpu::Transport transport{device, {.chunkBytes = chunk}};
                Source source{Dataset};
                auto write = host.allocate({bytes, 1, 1});
                for (std::size_t i = 0; i != bytes; ++i) Cpu::map(write)[i] = std::byte(i * 3 % 251);
                auto input = source.publish(std::move(write));
                auto read = send(transport, send(transport, input, gpu), receiver).read();
                auto reference = input.read();
                REQUIRE(std::ranges::equal(Cpu::map(read), Cpu::map(reference)), "the bytes survive the pieces");
                transport.close();
                done(transport, transport.drain());
            }
        REQUIRE(device.pendingCallbacks() == 0);
    }
    REQUIRE(::Wgpu::errorCount() == errors, "no validation errors");
}

TEST(Transfer_gpu_readback_in_pieces, Lattice::Fixture) {
    Device environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Cpu::Provider host{Host}, receiver{OtherHost};
        Gpu::Provider gpu{GpuDomain, device};
        Source source{Dataset};
        auto write = host.allocate({48, 1, 1});
        for (std::size_t i = 0; i != 48; ++i) Cpu::map(write)[i] = std::byte(i);
        auto input = source.publish(std::move(write));
        for (std::uint64_t chunk : {4, 8, 12, 20}) {
            Gpu::Transport transport{device, {.chunkBytes = chunk}};
            auto resident = send(transport, input, gpu);
            // Parts of the data, packed: pieces cross them.
            const Projection ends{{{0, 16}, {32, 16}}};
            auto operation = transport.start(
                {resident, Candidate{resident, ends, receiver.allocate(ends.layout(resident.layout()))},
                 TransferMode::Full, RangeSet{resident.layout().bytes, ends.parts()}, std::nullopt, ends});
            done(transport, operation.completion());
            auto read = operation.result().read();
            const auto bytes = Cpu::map(read);
            for (std::size_t i = 0; i != 32; ++i)
                REQUIRE(bytes[i] == std::byte(i < 16 ? i : i + 16), "every part where it belongs");
            transport.close();
            done(transport, transport.drain());
            REQUIRE(transport.stats().stagingBytes == 0, "the pieces give their staging back");
        }

        // Cancelled between pieces: stops, and leaves nothing behind.
        Gpu::Transport transport{device, {.chunkBytes = 16}};
        auto resident = send(transport, input, gpu);
        auto operation = transport.start(full(resident, receiver.allocate(resident.layout())));
        operation.requestCancel();
        until([&] { transport.serve(); },
              [&] { return operation.completion().status() != Completion::Status::Pending; });
        REQUIRE(operation.completion().status() == Completion::Status::Failed, "a cancelled readback fails");
        transport.close();
        done(transport, transport.drain());
        REQUIRE(transport.stats().stagingBytes == 0);
    }
    REQUIRE(::Wgpu::errorCount() == errors, "no validation errors");
}

TEST(Transfer_gpu_projection_upload_copy_and_readback, Lattice::Fixture) {
    Device environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Cpu::Provider host{Host}, receiver{OtherHost};
        Gpu::Provider gpu{GpuDomain, device}, other{OtherGpu, device};
        Gpu::Transport transport{device};
        const Projection ends{{{0, 16}, {32, 16}}};
        auto projected = [&](const Snapshot& snapshot, StorageProviderAPI& destination) {
            auto layout = ends.layout(snapshot.layout());
            auto operation =
                transport.start({snapshot, Candidate{snapshot, ends, destination.allocate(layout)}, TransferMode::Full,
                                 RangeSet{snapshot.layout().bytes, ends.parts()}, std::nullopt, ends});
            done(transport, operation.completion());
            return operation.result();
        };
        auto expect = [&](const Snapshot& snapshot) {
            auto read = send(transport, snapshot, receiver).read();
            const auto bytes = Cpu::map(read);
            for (std::size_t i = 0; i != 32; ++i)
                REQUIRE(bytes[i] == std::byte(i < 16 ? i : i + 16), "projected bytes at their places");
        };
        Source source{Dataset};
        auto write = host.allocate({48, 1, 1});
        for (std::size_t i = 0; i != 48; ++i) Cpu::map(write)[i] = std::byte(i);
        auto input = source.publish(std::move(write));
        expect(projected(input, gpu)); // CPU → GPU
        auto resident = send(transport, input, gpu);
        expect(projected(resident, other)); // GPU → GPU
        {
            auto read = projected(resident, receiver).read(); // GPU → CPU
            REQUIRE(Cpu::map(read)[16] == std::byte(32) && Cpu::map(read)[31] == std::byte(47));
        }
        const Projection odd{{{1, 4}}};
        REQUIRE(!transport.inspect({input, gpu, nullptr, &odd}).full, "unaligned parts are refused");
        transport.close();
        done(transport, transport.drain());
    }
    REQUIRE(device.resources().size() == 0);
    REQUIRE(::Wgpu::errorCount() == errors && !device.callbackError());
}
TEST(Transfer_gpu_unaligned_delta_and_staging_reuse, Lattice::Fixture) {
    Device environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Cpu::Provider host{Host}, receiver{OtherHost};
        Gpu::Provider gpu{GpuDomain, device};
        Gpu::Transport transport{device, {.inFlight = 2, .stagingBytes = 64}};
        Source source{Dataset};
        auto first = host.allocate({31, 1, 1});
        std::ranges::fill(Cpu::map(first), std::byte{5});
        auto a = source.publish(std::move(first));
        auto gpuA = send(transport, a, gpu);
        auto cpuA = send(transport, gpuA, receiver);
        auto write = host.allocate(a.layout());
        auto old = a.read();
        std::ranges::copy(Cpu::map(old), Cpu::map(write).begin());
        Cpu::map(write)[1] = std::byte{9};
        Cpu::map(write)[30] = std::byte{7};
        auto b = source.publish(std::move(write), Changes::since(a.stamp(), {{1, 1}, {30, 1}}));
        const ByteRange dirty[]{{1, 1}, {30, 1}};
        auto upload = transport.start(
            {b, Candidate{b, gpu.allocate(b.layout())}, TransferMode::Delta, RangeSet{31, dirty}, gpuA});
        done(transport, upload.completion());
        REQUIRE(upload.stats().logicalBytes == 2 && upload.stats().copiedBytes == 8 &&
                upload.stats().preparedBytes == 32);
        auto gpuB = upload.result();
        auto download = transport.start(
            {gpuB, Candidate{gpuB, receiver.allocate(b.layout())}, TransferMode::Delta, RangeSet{31, dirty}, cpuA});
        done(transport, download.completion());
        REQUIRE(download.stats().copiedBytes == 8 && download.stats().preparedBytes == 31);
        auto expected = b.read();
        auto result = download.result().read();
        REQUIRE(std::ranges::equal(Cpu::map(result), Cpu::map(expected)));
        auto previous = cpuA.read();
        REQUIRE(Cpu::map(previous)[1] == std::byte{5} && Cpu::map(previous)[30] == std::byte{5});
        REQUIRE(transport.stats().stagingAllocations == 1 && transport.stats().stagingReuses >= 1);
        transport.close();
        done(transport, transport.drain());
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0);
    REQUIRE(::Wgpu::errorCount() == errors);
}
TEST(Transfer_gpu_limits_cancellation_and_detached_work, Lattice::Fixture) {
    Device environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Cpu::Provider host{Host};
        Gpu::Provider gpu{GpuDomain, device};
        Source source{Dataset, host, {16}, {.buffers = 1}};
        auto write = source.write();
        std::ranges::fill(Cpu::map(*write), std::byte{3});
        auto snapshot = write->publish();
        auto transport = std::make_unique<Gpu::Transport>(device, Gpu::Limits{.inFlight = 1, .stagingBytes = 16});
        {
            auto operation = transport->start(full(snapshot, gpu.allocate(snapshot.layout())));
            REQUIRE(transport->stats().inFlight == 1 && transport->stats().stagingBytes == 16);
            rejects([&] { transport->start(full(snapshot, gpu.allocate(snapshot.layout()))); });
            operation.requestCancel();
        } // dropping the consumer must not release native work
        transport->close();
        auto drained = transport->drain();
        REQUIRE(drained.status() == Completion::Status::Pending);
        transport.reset();
        until([&] { device.serve(); }, [&] { return drained.status() != Completion::Status::Pending; });
        drained.requireReady();
        Gpu::Transport tooSmall{device, {.inFlight = 1, .stagingBytes = 15}};
        rejects([&] { tooSmall.start(full(snapshot, gpu.allocate(snapshot.layout()))); });
        tooSmall.close();
        tooSmall.drain().requireReady();
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0);
    REQUIRE(::Wgpu::errorCount() == errors);
}
TEST(Transfer_gpu_link_and_native_producer, Lattice::Fixture) {
    Device environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Cpu::Provider host{Host};
        Gpu::Provider gpu{GpuDomain, device};
        Gpu::Transport transport{device};
        Inline executor;
        Source source{Dataset, gpu, {16, 4, 1}, {.buffers = 1}};
        Link download{source, host, transport, executor};
        std::optional<ReadLease> output;
        auto subscription = download.followLatest([&](ReadLease read) { output = std::move(read); });
        auto write = source.write();
        const std::array<std::byte, 16> content{std::byte{8}, std::byte{4}};
        device.writeBuffer(Gpu::buffer(*write), 0, content);
        ::Wgpu::CommandList{device}.submit();
        auto produced = std::make_shared<CompletionSource>();
        device.onSubmittedWorkDone([produced](std::exception_ptr error) {
            if (error)
                produced->fail(error);
            else
                produced->succeed();
        });
        write->publish(Changes::full(), produced->completion());
        REQUIRE(!output);
        until([&] { transport.serve(); }, [&] { return output.has_value(); });
        REQUIRE(std::ranges::equal(Cpu::map(*output), content));
        REQUIRE(!download.error());
        // An alias needs neither copy usage nor a transfer allocation.
        Gpu::Provider shaderOnly{OtherGpu, device, ::Wgpu::BufferUsage::Storage};
        Source resident{{12, 35}, shaderOnly, {16}, {.buffers = 1}};
        Link alias{resident, shaderOnly, transport, executor};
        auto native = resident.write();
        native->publish(); // freshly created GPU buffers are zero initialized
        auto read = alias.read();
        REQUIRE(read && alias.stats().copiedBytes == 0 && alias.poolStats().allocated == 0);
        auto consumerDone = std::make_shared<CompletionSource>();
        ::Wgpu::CommandList{device}.submit();
        device.onSubmittedWorkDone([consumerDone](std::exception_ptr error) {
            if (error)
                consumerDone->fail(error);
            else
                consumerDone->succeed();
        });
        read->releaseAfter(consumerDone->completion());
        read.reset();
        REQUIRE(!resident.write(), "native consumer pins the single buffer");
        done(transport, consumerDone->completion());
        REQUIRE(resident.write().has_value());
        alias.close();
        alias.drain().requireReady();
        download.close();
        download.drain().requireReady();
        transport.close();
        done(transport, transport.drain());
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0);
    REQUIRE(::Wgpu::errorCount() == errors);
}
TEST(Transfer_gpu_rejects_foreign_device_and_invalid_usage, Lattice::Fixture) {
    Device environment;
    auto& device = *environment.device;
    ::Wgpu::Device foreignDevice{environment.instance};
    const auto errors = ::Wgpu::errorCount();
    {
        Cpu::Provider host{Host};
        Gpu::Provider foreign{GpuDomain, foreignDevice};
        Gpu::Provider shaderOnly{GpuDomain, device, ::Wgpu::BufferUsage::Storage};
        Gpu::Provider copyable{OtherGpu, device};
        Gpu::Transport transport{device};
        Source source{Dataset};
        auto input = source.publish(host.allocate({16}));
        REQUIRE(!transport.inspect({input, foreign}).full);
        rejects([&] { transport.start(full(input, foreign.allocate(input.layout()))); });
        auto invalidMap = shaderOnly.allocate({16});
        rejects([&] { device.mapReadAsync(Gpu::buffer(invalidMap), 16, [](auto) {}, [](auto) {}); });
        Source resident{{12, 36}};
        auto snapshot = resident.publish(std::move(invalidMap));
        auto support = transport.inspect({snapshot, shaderOnly});
        REQUIRE(support.alias && !support.full);
        rejects([&] { transport.start(full(snapshot, host.allocate(snapshot.layout()))); });
        Source readback{{12, 37}};
        auto gpu = readback.publish(copyable.allocate({16}));
        Gpu::Transport small{device, {.inFlight = 1, .stagingBytes = 15}};
        rejects([&] { small.start(full(gpu, host.allocate(gpu.layout()))); });
        REQUIRE(small.stats().stagingBuffers == 0 && small.stats().inFlight == 0);
        small.close();
        small.drain().requireReady();
        transport.close();
        transport.drain().requireReady();
    }
    REQUIRE(device.resources().size() == 0 && foreignDevice.resources().size() == 0);
    REQUIRE(device.pendingCallbacks() == 0 && ::Wgpu::errorCount() == errors);
}
TEST(Transfer_gpu_shared_transport_admission_and_owner_context, Lattice::Fixture) {
    Device environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Cpu::Provider host{Host};
        Gpu::Provider gpu{GpuDomain, device};
        Inline executor;
        // In-flight limit and staging budget are both transient: no version is lost.
        for (auto limits :
             {Gpu::Limits{.inFlight = 1, .stagingBytes = 64}, Gpu::Limits{.inFlight = 2, .stagingBytes = 16}}) {
            Gpu::Transport transport{device, limits};
            Source first{Dataset, host, {16}, {.buffers = 1}};
            Source second{{12, 36}, host, {16}, {.buffers = 1}};
            Link a{first, gpu, transport, executor};
            Link b{second, gpu, transport, executor};
            auto write = first.write();
            std::ranges::fill(Cpu::map(*write), std::byte{1});
            const auto firstStamp = write->publish().stamp();
            write = second.write();
            std::ranges::fill(Cpu::map(*write), std::byte{2});
            const auto secondStamp = write->publish().stamp();
            REQUIRE(transport.stats().inFlight == 1 && transport.admission().status() == Completion::Status::Pending);
            until([&] { transport.serve(); }, [&] { return a.read() && b.read(); });
            REQUIRE(a.read()->stamp() == firstStamp && b.read()->stamp() == secondStamp);
            REQUIRE(!a.error() && !b.error());
            a.close();
            b.close();
            a.drain().requireReady();
            b.drain().requireReady();
            transport.close();
            done(transport, transport.drain());
        }
        // A call from another thread while the owner context is inside the transport is rejected.
        Gpu::Transport transport{device};
        bool called = false, rejected = false;
        ::Wgpu::CommandList{device}.submit();
        device.onSubmittedWorkDone([&](std::exception_ptr) {
            called = true;
            std::thread other([&] {
                try {
                    transport.stats();
                } catch (const Lattice::ExceptionBase&) { rejected = true; }
            });
            other.join();
        });
        until([&] { transport.serve(); }, [&] { return called; });
        REQUIRE(rejected, "concurrent use is reported instead of racing");
        transport.close();
        transport.drain().requireReady();
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0);
    REQUIRE(::Wgpu::errorCount() == errors);
}
// Written on the CPU, read on the GPU; written on the GPU, read on the CPU: each time exactly
// the requested version, the ones nobody asked for stay where they are.
TEST(Transfer_versions_cpu_gpu_exact, Lattice::Fixture) {
    Device environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Inline executor;
        Cpu::Domain host{Host, executor};
        Gpu::Domain gpu{GpuDomain, device, executor};
        Versions positions{Dataset, {16, 4, 1}};
        const auto onHost = [&](std::byte value) {
            auto write = positions.write(host);
            std::ranges::fill(Cpu::map(*write), value);
            return positions.publish(std::move(*write));
        };
        const auto onGpu = [&](std::byte value) {
            auto write = positions.write(gpu);
            std::array<std::byte, 16> content;
            content.fill(value);
            device.writeBuffer(Gpu::buffer(*write), 0, content);
            ::Wgpu::CommandList{device}.submit();
            auto produced = std::make_shared<CompletionSource>();
            device.onSubmittedWorkDone([produced](std::exception_ptr error) {
                if (error)
                    produced->fail(error);
                else
                    produced->succeed();
            });
            return positions.publish(std::move(*write), produced->completion());
        };
        const auto arrived = [&](const Delivery& delivery) {
            until([&] { gpu.serve(); }, [&] { return delivery.completion().status() != Completion::Status::Pending; });
            delivery.completion().requireReady();
            return delivery.read();
        };
        const auto all = [](std::span<const std::byte> bytes, std::byte value) {
            return std::ranges::all_of(bytes, [value](std::byte b) { return b == value; });
        };
        const auto first = onHost(std::byte{1});
        onHost(std::byte{2});
        {
            const auto uploaded = arrived(positions.read(first, gpu));
            REQUIRE((uploaded.stamp() == first.stamp() && uploaded.storage().domain() == GpuDomain));
            REQUIRE((positions.stats().copiedBytes == 16), "only the requested version went to the GPU");
            const auto back = send(static_cast<Gpu::Transport&>(gpu.transport()), uploaded.snapshot(), host.provider());
            REQUIRE((all(Cpu::map(back.read()), std::byte{1})), "the GPU holds the older version's bytes");
        }
        const auto third = onGpu(std::byte{3});
        REQUIRE((arrived(positions.read(third, gpu)).storage().domain() == GpuDomain &&
                 positions.stats().copiedBytes == 16),
                "written on the GPU, read there: no copy");
        const auto downloaded = arrived(positions.read(third, host));
        REQUIRE((downloaded.stamp() == third.stamp() && all(Cpu::map(downloaded), std::byte{3})),
                "written on the GPU, read on the CPU");
        positions.close();
        until([&] { gpu.serve(); }, [&] { return positions.idle(); });
        gpu.close();
        host.close();
        until([&] { gpu.serve(); }, [&] { return gpu.drain().status() != Completion::Status::Pending; });
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0);
    REQUIRE(::Wgpu::errorCount() == errors);
}
}
#endif
