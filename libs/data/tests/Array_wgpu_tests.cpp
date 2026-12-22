#ifdef DATA_GPU
#include <lattice-test/Tests.hpp>
#include <data/Array.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Input.hpp>
#include <data-wgpu/Wgpu.hpp>
#include <transfer-cpu/Domain.hpp>
#include <transfer-wgpu/Domain.hpp>
#include <wgpu/ComputePass.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>

namespace {
namespace Gpu = Transfer::Wgpu;
using Coordinate = std::array<float, 3>;
using Array = Data::Array<Coordinate>;

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};
struct Environment {
    ::Wgpu::Instance instance;
    std::unique_ptr<::Wgpu::Device> device;
    Environment() {
        try {
            device = std::make_unique<::Wgpu::Device>(instance);
        } catch (const std::exception& error) { SKIP(error.what()); }
    }
};

template<class Ready>
void until(Gpu::Transport& transport, Ready ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!ready() && std::chrono::steady_clock::now() < deadline) {
        transport.serve();
        std::this_thread::yield();
    }
    REQUIRE(ready(), "GPU completion before timeout");
}

Transfer::Operation copy(Gpu::Transport& transport, const Transfer::Snapshot& snapshot,
                         Transfer::StorageProviderAPI& destination) {
    const Transfer::ByteRange all{0, snapshot.layout().bytes};
    return transport.start({snapshot, Transfer::Candidate{snapshot, destination.allocate(snapshot.layout())},
                            Transfer::TransferMode::Full,
                            Transfer::RangeSet{snapshot.layout().bytes, std::span{&all, 1}}});
}

template<class T>
Transfer::ReadLease download(Gpu::Transport& transport, const Data::Wgpu::ArrayView<const T>&,
                             const Transfer::Snapshot& snapshot, Transfer::Cpu::Provider& destination) {
    auto operation = copy(transport, snapshot, destination);
    until(transport, [&] { return operation.completion().status() != Async::Completion::Status::Pending; });
    operation.completion().requireReady();
    return operation.result().read();
}

TEST(Data_gpuArrayRoundtripPreservesTypedValuesAndVersion, Lattice::Fixture) {
    Environment environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Inline executor;
        Transfer::Cpu::Domain host{{1}, executor};
        Transfer::Cpu::Provider receiver{{3}};
        Gpu::Domain domain{{2}, device, executor};
        auto& transport = static_cast<Gpu::Transport&>(domain.transport());
        for (size_t count : {0, 1, 65, 1025}) {
            Array source{Transfer::uniqueDataset(), count};
            Data::ArrayInput<Coordinate> input{source, domain};
            auto write = source.write(host);
            auto values = Data::Cpu::write<Coordinate>(*write).values();
            for (size_t i = 0; i < count; ++i) values[i] = {float(i), 2, 3};
            const auto stamp = source.publish(std::move(*write)).stamp();
            if (count) REQUIRE(!input.read(), "native upload completion has not been served");
            until(transport, [&] { return bool(input.read()); });
            auto gpu = input.read();
            const auto native = Data::Wgpu::read<Coordinate>(*gpu);
            REQUIRE(gpu->stamp() == stamp && gpu->storage().domain() == Transfer::DomainId{2});
            REQUIRE(native.size() == count && native.size_bytes() == count * sizeof(Coordinate));
            REQUIRE(input.stats().copiedBytes == count * sizeof(Coordinate));
            auto returned = download<Coordinate>(transport, native, gpu->snapshot(), receiver);
            REQUIRE(returned.stamp() == stamp && returned.storage().domain() == Transfer::DomainId{3});
            const auto returnedValues = Data::Cpu::read<Coordinate>(returned).values();
            for (size_t i = 0; i < count; ++i) REQUIRE((returnedValues[i] == Coordinate{float(i), 2, 3}));
            bool rejected = false;
            try {
                (void)Data::Wgpu::read<float>(*gpu);
            } catch (const Lattice::ExceptionBase&) { rejected = true; }
            REQUIRE(rejected);
            input.close();
            REQUIRE(!input.idle());
            gpu.reset();
            REQUIRE(input.idle());
            source.close();
        }
        domain.close();
        until(transport, [&] { return domain.drain().status() != Async::Completion::Status::Pending; });
        domain.drain().requireReady();
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0 && ::Wgpu::errorCount() == errors);
}

TEST(Data_gpuArrayPaddingAndOldNativeViews, Lattice::Fixture) {
    Environment environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Inline executor;
        Transfer::Cpu::Domain host{{1}, executor};
        Transfer::Cpu::Provider receiver{{3}};
        Gpu::Domain domain{{2}, device, executor};
        auto& transport = static_cast<Gpu::Transport&>(domain.transport());
        Data::Array<uint8_t> source{Transfer::uniqueDataset(), 5};
        Data::ArrayInput<uint8_t> input{source, domain};
        auto write = source.write(host);
        std::ranges::fill(Data::Cpu::write<uint8_t>(*write).values(), uint8_t{3});
        const auto first = source.publish(std::move(*write)).stamp();
        until(transport, [&] { return bool(input.read()); });
        auto old = input.read();
        const auto oldView = Data::Wgpu::read<uint8_t>(*old);
        REQUIRE(oldView.size() == 5 && oldView.size_bytes() == 5 && oldView.buffer().size() == 8);
        REQUIRE(input.stats().logicalBytes == 5 && input.stats().copiedBytes == 8);
        auto next = source.write(host);
        std::ranges::fill(Data::Cpu::write<uint8_t>(*next).values(), uint8_t{9});
        const auto second = source.publish(std::move(*next)).stamp();
        REQUIRE(input.read()->stamp() == first);
        until(transport, [&] { return input.read()->stamp() == second; });
        auto latest = input.read();
        const auto latestView = Data::Wgpu::read<uint8_t>(*latest);
        REQUIRE(&oldView.buffer() != &latestView.buffer());
        auto previous = download<uint8_t>(transport, oldView, old->snapshot(), receiver);
        auto current = download<uint8_t>(transport, latestView, latest->snapshot(), receiver);
        REQUIRE(previous.stamp() == first && current.stamp() == second);
        for (auto value : Data::Cpu::read<uint8_t>(previous).values()) REQUIRE(value == 3);
        for (auto value : Data::Cpu::read<uint8_t>(current).values()) REQUIRE(value == 9);
        input.close();
        old.reset();
        latest.reset();
        REQUIRE(input.idle());
        source.close();
        domain.close();
        until(transport, [&] { return domain.drain().status() != Async::Completion::Status::Pending; });
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0 && ::Wgpu::errorCount() == errors);
}

} // namespace
#endif
