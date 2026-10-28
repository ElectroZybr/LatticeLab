#include <lattice-test/Tests.hpp>
#include <wgpu/CommandList.hpp>
#include <Lattice/tools/Exception.hpp>
#include <array>
#include <algorithm>
#include <stdexcept>
#include <chrono>
#include <memory>
#include <thread>

namespace {
// Drain before stack-captured callback state is destroyed, even if a REQUIRE fails.
struct DrainCallbacks {
    Wgpu::Device& device;
    ~DrainCallbacks() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (device.pendingCallbacks() && std::chrono::steady_clock::now() < deadline) {
            device.progress();
            std::this_thread::yield();
        }
    }
};
}

TEST(Wgpu_async_submission_and_mapping, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> device;
    try {
        device = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    const auto errors = Wgpu::errorCount();
    {
        Wgpu::Buffer source{*device,
                            {.size = 16,
                             .usage = Wgpu::BufferUsage::CopySource | Wgpu::BufferUsage::CopyDestination,
                             .label = "async/source"}};
        Wgpu::Buffer stage{*device,
                           {.size = 16,
                            .usage = Wgpu::BufferUsage::MapRead | Wgpu::BufferUsage::CopyDestination,
                            .label = "async/stage"}};
        const std::array<std::byte, 16> input{std::byte{6}, std::byte{9}};
        device->writeBuffer(source, 0, input);
        Wgpu::CommandList commands{*device};
        commands.copyBuffer(source, 0, stage, 0, 16);
        commands.submit();
        unsigned fences = 0, mappings = 0, consumed = 0;
        std::exception_ptr error;
        const DrainCallbacks drain{*device};
        device->onSubmittedWorkDone([&](std::exception_ptr e) {
            error = e;
            ++fences;
        });
        device->submitWrites(); // later work has its own completion registration
        device->onSubmittedWorkDone([&](std::exception_ptr e) {
            if (e) error = e;
            ++fences;
        });
        device->mapReadAsync(
            stage, 16,
            [&](std::span<const std::byte> data) {
                ++consumed;
                if (!std::ranges::equal(data, input)) throw std::runtime_error("Wrong async bytes");
            },
            [&](std::exception_ptr e) {
                if (e) error = e;
                ++mappings;
            });
        // Native submit/poll may complete operations, but delivery belongs to progress().
        device->submitWrites();
        device->wait();
        REQUIRE(device->pendingCallbacks() == 3 && fences == 0 && mappings == 0 && consumed == 0);
        const auto pump = [&] {
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (device->pendingCallbacks() && std::chrono::steady_clock::now() < deadline) {
                device->progress();
                std::this_thread::yield();
            }
            REQUIRE(device->pendingCallbacks() == 0);
        };
        pump();
        if (error) std::rethrow_exception(error);
        REQUIRE(fences == 2 && mappings == 1 && consumed == 1);
        // A C++ consumer failure must still unmap and permit reuse.
        bool failed = false;
        const DrainCallbacks failedDrain{*device};
        device->mapReadAsync(
            stage, 16, [](auto) { throw std::runtime_error("Consumer failure"); },
            [&](std::exception_ptr e) { failed = bool(e); });
        pump();
        REQUIRE(failed);
        bool reused = false;
        const DrainCallbacks reusedDrain{*device};
        device->mapReadAsync(stage, 16, [](auto) {}, [&](std::exception_ptr e) { reused = !e; });
        pump();
        REQUIRE(reused && !device->callbackError());
        device->onSubmittedWorkDone([](std::exception_ptr) { throw std::runtime_error("Done failure"); });
        pump();
        REQUIRE(device->callbackError());
    }
    REQUIRE(device->resources().size() == 0 && Wgpu::errorCount() == errors);
}

TEST(Wgpu_callback_can_release_device, Lattice::Fixture) {
    Wgpu::Instance instance;
    std::unique_ptr<Wgpu::Device> device;
    try {
        device = std::make_unique<Wgpu::Device>(instance);
    } catch (const std::exception& e) { SKIP(e.what()); }
    const auto errors = Wgpu::errorCount();
    unsigned called = 0;
    // progress() must retain its state and native refs after the callback drops its owner.
    device->onSubmittedWorkDone([&](std::exception_ptr) {
        ++called;
        device.reset();
    });
    device->wait();
    device->progress();
    REQUIRE(!device && called == 1 && Wgpu::errorCount() == errors);
}
