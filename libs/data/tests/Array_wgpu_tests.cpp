#ifdef DATA_GPU
#include <lattice-test/Tests.hpp>
#include <datawgpu/Array.hpp>
#include <datawgpu/ArrayInput.hpp>
#include <transferwgpu/Domain.hpp>
#include <wgpu/ComputePass.hpp>
#include <wgpu/ShaderFile.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>

namespace {
namespace Gpu = Transfer::Wgpu;
using Coordinate = std::array<float, 3>;
using Array = Data::Array<Coordinate>;
using GpuArray = Data::Wgpu::Array<Coordinate>;
constexpr uint32_t Workgroup = 64;

template<class T>
concept HasValues = requires(T& value) { value.values(); };
static_assert(HasValues<Array::Read> && !HasValues<GpuArray::Read>);
static_assert(HasValues<Array::Write> && !HasValues<GpuArray::Write>);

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
        transport.progress();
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
typename Data::Array<T>::Read download(Gpu::Transport& transport, const typename Data::Wgpu::Array<T>::Read& read,
                                       Transfer::Cpu::Provider& destination) {
    auto operation = copy(transport, read.snapshot(), destination);
    until(transport, [&] { return operation.completion().status() != Async::Completion::Status::Pending; });
    operation.completion().requireReady();
    return typename Data::Array<T>::Read{operation.result().read()};
}

TEST(Data_gpuArrayRoundtripPreservesTypedValuesAndVersion, Lattice::Fixture) {
    Environment environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Transfer::Cpu::Provider host{{1}}, receiver{{3}};
        Inline executor;
        Gpu::Domain domain{{2}, device, executor};
        auto& transport = static_cast<Gpu::Transport&>(domain.transport());
        for (size_t count : {0, 1, 65, 1025}) {
            Array source{Transfer::uniqueDataset(), host, count};
            Data::Wgpu::ArrayInput<Coordinate> input{source, domain};
            auto write = source.tryWrite();
            for (size_t i = 0; i < count; ++i) write->values()[i] = {float(i), 2, 3};
            const auto stamp = write->publish().stamp();
            if (count) REQUIRE(!input.tryRead(), "native upload completion has not been served");
            until(transport, [&] { return bool(input.tryRead()); });
            auto gpu = input.tryRead();
            const auto native = gpu->view();
            REQUIRE(gpu->stamp() == stamp && gpu->domain() == Transfer::DomainId{2});
            REQUIRE(native.size() == count && native.size_bytes() == count * sizeof(Coordinate));
            REQUIRE(Array::layout(count) == GpuArray::layout(count));
            REQUIRE(input.stats().copiedBytes == count * sizeof(Coordinate));
            auto returned = download<Coordinate>(transport, *gpu, receiver);
            REQUIRE(returned.stamp() == stamp && returned.domain() == Transfer::DomainId{3});
            for (size_t i = 0; i < count; ++i) REQUIRE((returned.values()[i] == Coordinate{float(i), 2, 3}));
            bool rejected = false;
            try {
                Data::Wgpu::Array<float>::Read wrong{gpu->snapshot().read()};
            } catch (const Lattice::ExceptionBase&) { rejected = true; }
            REQUIRE(rejected);
            input.close();
            REQUIRE(!input.idle());
            gpu.reset();
            REQUIRE(input.idle());
        }
        domain.close();
        until(transport, [&] { return domain.drain().status() != Async::Completion::Status::Pending; });
        domain.drain().requireReady();
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0 && ::Wgpu::errorCount() == errors);
}

TEST(Data_gpuOwnedArrayComputeAndLocalAliasRetainLeases, Lattice::Fixture) {
    Environment environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Transfer::Cpu::Provider host{{1}}, receiver{{3}};
        Inline executor;
        Gpu::Domain domain{{2}, device, executor};
        auto& transport = static_cast<Gpu::Transport&>(domain.transport());
        constexpr size_t count = 65;
        Array source{Transfer::uniqueDataset(), host, count};
        auto initial = source.tryWrite();
        std::ranges::fill(initial->values(), Coordinate{1, 2, 3});
        initial->publish();
        Data::Wgpu::ArrayInput<Coordinate> input{source, domain};
        until(transport, [&] { return bool(input.tryRead()); });
        auto old = input.tryRead();
        const auto inputView = old->view();

        GpuArray output{Transfer::uniqueDataset(), domain.provider(), count, {.buffers = 1}};
        auto write = output.tryWrite();
        const auto outputView = write->view();
        auto code = ::Wgpu::readShader(DATA_TESTS_SHADERS "/ArrayScale.wgsl");
        ::Wgpu::requireShaderConstant(code, "WORKGROUP", Workgroup, "array-scale");
        ::Wgpu::Shader shader{device, {.source = code, .label = "array-scale"}};
        const std::array entries{
            ::Wgpu::LayoutEntry{
                .binding = 0, .type = ::Wgpu::BindingType::ReadOnlyStorage, .visibility = ::Wgpu::ShaderStage::Compute},
            ::Wgpu::LayoutEntry{
                .binding = 1, .type = ::Wgpu::BindingType::Storage, .visibility = ::Wgpu::ShaderStage::Compute}};
        ::Wgpu::BindingLayout layout{device, entries};
        ::Wgpu::ComputePipeline pipeline{device, shader, {.layouts = {&layout}}};
        const std::array buffers{
            ::Wgpu::Binding{.binding = 0, .buffer = &inputView.buffer(), .size = inputView.size_bytes()},
            ::Wgpu::Binding{.binding = 1, .buffer = &outputView.buffer(), .size = outputView.size_bytes()}};
        ::Wgpu::BindingSet bindings{device, layout, buffers};
        ::Wgpu::CommandList commands{device};
        {
            ::Wgpu::ComputePass pass{commands};
            pass.setPipeline(pipeline);
            pass.setBindings(0, bindings);
            pass.dispatch(::Wgpu::workgroups(count * 3, Workgroup));
        }
        Async::CompletionSource produced;
        commands.submit();
        const auto stamp = write->publish({}, produced.completion()).stamp();
        old->releaseAfter(produced.completion());
        device.onSubmittedWorkDone([&](std::exception_ptr error) {
            if (error)
                produced.fail(error);
            else
                produced.succeed();
        });
        REQUIRE(!output.tryRead(), "GPU publication remains pending until native completion");
        bool rejected = false;
        try {
            (void)write->view();
        } catch (const Lattice::ExceptionBase&) { rejected = true; }
        REQUIRE(rejected);

        Data::Wgpu::ArrayInput<Coordinate> alias{output, domain};
        auto newer = source.tryWrite();
        std::ranges::fill(newer->values(), Coordinate{7, 8, 9});
        const auto newStamp = newer->publish().stamp();
        input.close();
        // releaseAfter still pins the input even though its public Read was consumed.
        REQUIRE(!input.idle() || produced.completion().status() != Async::Completion::Status::Pending);
        until(transport, [&] { return bool(alias.tryRead()); });
        auto resident = alias.tryRead();
        REQUIRE(resident->stamp() == stamp && &resident->view().buffer() == &outputView.buffer());
        REQUIRE(alias.stats().copiedBytes == 0 && newStamp != stamp);
        auto returned = download<Coordinate>(transport, *resident, receiver);
        for (const auto& value : returned.values()) REQUIRE((value == Coordinate{2, 4, 6}));
        REQUIRE(input.idle());
        Async::CompletionSource consumed;
        resident->releaseAfter(consumed.completion());
        resident.reset();
        alias.close();
        REQUIRE(!alias.idle() && !output.tryWrite(), "one GPU allocation remains pinned by the consumer");
        consumed.succeed();
        REQUIRE(alias.idle() && output.tryWrite().has_value());
        domain.close();
        until(transport, [&] { return domain.drain().status() != Async::Completion::Status::Pending; });
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0 && ::Wgpu::errorCount() == errors);
}

TEST(Data_gpuArrayPaddingAndOldNativeViews, Lattice::Fixture) {
    Environment environment;
    auto& device = *environment.device;
    const auto errors = ::Wgpu::errorCount();
    {
        Transfer::Cpu::Provider host{{1}}, receiver{{3}};
        Inline executor;
        Gpu::Domain domain{{2}, device, executor};
        auto& transport = static_cast<Gpu::Transport&>(domain.transport());
        Data::Array<uint8_t> source{Transfer::uniqueDataset(), host, 5};
        Data::Wgpu::ArrayInput<uint8_t> input{source, domain};
        auto write = source.tryWrite();
        std::ranges::fill(write->values(), uint8_t{3});
        const auto first = write->publish().stamp();
        until(transport, [&] { return bool(input.tryRead()); });
        auto old = input.tryRead();
        REQUIRE(old->view().size() == 5 && old->view().size_bytes() == 5 && old->view().buffer().size() == 8);
        REQUIRE(input.stats().logicalBytes == 5 && input.stats().copiedBytes == 8);
        auto next = source.tryWrite();
        std::ranges::fill(next->values(), uint8_t{9});
        const auto second = next->publish().stamp();
        REQUIRE(input.tryRead()->stamp() == first);
        until(transport, [&] { return input.tryRead()->stamp() == second; });
        auto latest = input.tryRead();
        REQUIRE(&old->view().buffer() != &latest->view().buffer());
        auto previous = download<uint8_t>(transport, *old, receiver);
        auto current = download<uint8_t>(transport, *latest, receiver);
        REQUIRE(previous.stamp() == first && current.stamp() == second);
        for (auto value : previous.values()) REQUIRE(value == 3);
        for (auto value : current.values()) REQUIRE(value == 9);
        input.close();
        old.reset();
        latest.reset();
        REQUIRE(input.idle());
        domain.close();
        until(transport, [&] { return domain.drain().status() != Async::Completion::Status::Pending; });
    }
    REQUIRE(device.resources().size() == 0 && device.pendingCallbacks() == 0 && ::Wgpu::errorCount() == errors);
}
}
#endif
