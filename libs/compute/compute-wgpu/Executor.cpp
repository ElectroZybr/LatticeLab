#include "Executor.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <transfer-wgpu/Storage.hpp>
#include <wgpu/ComputePass.hpp>
#include <wgpu/Kernel.hpp>

namespace Compute {
namespace {
using Error = Lattice::Exception<WgpuExecutor>;

bool sameBindings(std::span<const ::Wgpu::Binding> a, std::span<const WGPUBuffer> natives,
                  std::span<const ::Wgpu::Binding> b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].binding != b[i].binding || natives[i] != b[i].buffer->native() || a[i].offset != b[i].offset ||
            a[i].size != b[i].size)
            return false;
    }
    return true;
}

} // namespace

struct WgpuExecutor::CachedPipeline {
    CachedPipeline(::Wgpu::Device& device, const ::Wgpu::ShaderSpec& spec, uint32_t slotSize)
        : slotSize(slotSize), shaderDesc(spec.load()), entries(::Wgpu::computeBindings(shaderDesc.source)),
          workgroup(::Wgpu::workgroupSize(shaderDesc.source, std::string(spec.entry))) {
        const auto errorsBefore = ::Wgpu::errorCount();
        shader = std::make_unique<::Wgpu::Shader>(device, shaderDesc);
        // `dynamicOffset` включается на uniform-слотах, которые приходят из кольцевого буфера.
        if (::Wgpu::errorCount() != errorsBefore)
            throw Error("{}: GPU rejected shader '{}'", spec.cacheKey(), shaderDesc.label);
    }

    void ensurePipeline(::Wgpu::Device& device, std::span<const uint8_t> isDynamic, std::string_view entry,
                        std::string_view label) {
        if (pipeline && dynamicFlags.size() == isDynamic.size() &&
            std::equal(dynamicFlags.begin(), dynamicFlags.end(), isDynamic.begin()))
            return;
        if (entries.size() != isDynamic.size())
            throw Error("{}: {} arguments for {} shader bindings", label, isDynamic.size(), entries.size());
        dynamicFlags.assign(isDynamic.begin(), isDynamic.end());
        auto layoutEntries = entries;
        for (size_t i = 0; i < layoutEntries.size(); ++i) {
            if (layoutEntries[i].type == ::Wgpu::BindingType::Uniform) {
                layoutEntries[i].dynamicOffset = dynamicFlags[i] != 0;
            } else {
                layoutEntries[i].dynamicOffset = false;
            }
        }
        bindingSet.reset();
        bound.clear();
        natives.clear();
        pipeline.reset();
        layout.reset();
        const auto errorsBefore = ::Wgpu::errorCount();
        layout = std::make_unique<::Wgpu::BindingLayout>(device, layoutEntries, std::string(label));
        pipeline = std::make_unique<::Wgpu::ComputePipeline>(device, *shader,
                                                             ::Wgpu::ComputePipelineDesc{.layouts = {layout.get()},
                                                                                         .entry = std::string(entry),
                                                                                         .label = std::string(label)});
        if (::Wgpu::errorCount() != errorsBefore) throw Error("{}: GPU rejected compute pipeline", label);
    }

    uint32_t slotSize = 256;
    ::Wgpu::ShaderDesc shaderDesc;
    std::vector<::Wgpu::LayoutEntry> entries;
    uint32_t workgroup = 64;
    std::vector<uint8_t> dynamicFlags;
    std::unique_ptr<::Wgpu::Shader> shader;
    std::unique_ptr<::Wgpu::BindingLayout> layout;
    std::unique_ptr<::Wgpu::ComputePipeline> pipeline;
    std::unique_ptr<::Wgpu::BindingSet> bindingSet;
    std::vector<::Wgpu::Binding> bound;
    std::vector<WGPUBuffer> natives;
};

struct WgpuExecutor::State {
    std::unordered_map<std::string, std::unique_ptr<CachedPipeline>> pipelines;
    std::unique_ptr<::Wgpu::Buffer> ring;
    uint32_t ringSlots = 256;
    uint32_t ringCursor = 0;
};

WgpuExecutor::WgpuExecutor(Machine::GpuDevice& device) : WgpuExecutor(device.device(), device.memory()) {}

WgpuExecutor::WgpuExecutor(::Wgpu::Device& device, Transfer::DomainAPI& memory)
    : device_(device), memory_(memory),
      uniformAlignment_(std::max<uint32_t>(256, device.limits().minUniformBufferOffsetAlignment)),
      state_(std::make_unique<State>()) {
    state_->ring = std::make_unique<::Wgpu::Buffer>(
        device_, ::Wgpu::BufferDesc{.size = size_t(uniformAlignment_) * state_->ringSlots,
                                    .usage = ::Wgpu::BufferUsage::Uniform | ::Wgpu::BufferUsage::CopyDestination,
                                    .label = "Compute/uniform-ring"});
}

WgpuExecutor::~WgpuExecutor() { state_.reset(); }

void WgpuExecutor::serve() {
    device_.serve();
    memory_.serve();
}

void WgpuExecutor::wait() {
    device_.wait();
    device_.serve();
    memory_.serve();
}

void WgpuExecutor::writeBytes(Transfer::WriteLease& dst, std::span<const std::byte> src) {
    auto& buf = Transfer::Wgpu::buffer(dst);
    const size_t aligned = (src.size() + 3u) & ~size_t{3u};
    if (aligned == src.size()) {
        device_.writeBuffer(buf, 0, src);
        return;
    }
    std::vector<std::byte> padded(aligned, std::byte{0});
    if (!src.empty()) std::memcpy(padded.data(), src.data(), src.size());
    device_.writeBuffer(buf, 0, padded);
}

void WgpuExecutor::readBytes(const Transfer::ReadLease&, std::span<std::byte>) {
    throw Error("WgpuExecutor::readBytes: direct host read from GPU buffer requires a host device");
}

void WgpuExecutor::warmup(const ImplEntry& impl, std::string_view /*opPath*/) {
    auto* payload = static_cast<const Detail::WgpuPayload*>(impl.backendPayload.get());
    if (!payload) return;
    for (const auto* spec : payload->warmupSpecs) {
        if (spec) (void)getOrCreatePipeline(*spec);
    }
}

WgpuExecutor::RingSlice WgpuExecutor::writeRingUniform(std::span<const std::byte> data) {
    if (data.size() > uniformAlignment_)
        throw Error("inline uniform of {} bytes exceeds ring slot size {}", data.size(), uniformAlignment_);
    if (state_->ringCursor >= state_->ringSlots) {
        // Все слоты кольца заняты — дожидаемся очереди и начинаем сначала.
        device_.wait();
        state_->ringCursor = 0;
    }
    const uint32_t offset = state_->ringCursor++ * uniformAlignment_;
    device_.writeBuffer(*state_->ring, offset, data);
    return {.buffer = state_->ring.get(), .offset = offset, .slotSize = uniformAlignment_};
}

WgpuExecutor::CachedPipeline& WgpuExecutor::getOrCreatePipeline(const ::Wgpu::ShaderSpec& spec) {
    const std::string key = spec.cacheKey();
    if (const auto it = state_->pipelines.find(key); it != state_->pipelines.end()) return *it->second;
    auto entry = std::make_unique<CachedPipeline>(device_, spec, uniformAlignment_);
    auto& ref = *entry;
    state_->pipelines.emplace(key, std::move(entry));
    return ref;
}

void WgpuExecutor::dispatch(CachedPipeline& cached, ::Wgpu::CommandList& commands, uint64_t count,
                            std::span<const WgpuDispatchArg> args) {
    std::vector<uint8_t> isDynamic(args.size(), 0);
    std::vector<::Wgpu::Binding> bindings;
    bindings.reserve(args.size());
    std::vector<uint32_t> dynamicOffsets;

    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.isInlineUniform) {
            const auto slice = writeRingUniform(a.inlineBytes);
            isDynamic[i] = 1;
            // Для dynamic offset в WebGPU `size` обязан быть размером окна (slotSize), а не всего кольца.
            bindings.push_back({.binding = uint32_t(i), .buffer = slice.buffer, .offset = 0, .size = slice.slotSize});
            dynamicOffsets.push_back(slice.offset);
        } else {
            const uint64_t sz = a.size ? a.size : a.buffer->size();
            bindings.push_back({.binding = uint32_t(i), .buffer = a.buffer, .offset = a.offset, .size = sz});
        }
    }

    cached.ensurePipeline(device_, isDynamic, "main", cached.shaderDesc.label);
    if (!cached.bindingSet || !sameBindings(cached.bound, cached.natives, bindings)) {
        cached.bindingSet.reset();
        cached.bindingSet = std::make_unique<::Wgpu::BindingSet>(device_, *cached.layout, bindings);
        cached.bound = bindings;
        cached.natives.clear();
        for (const auto& b : bindings) cached.natives.push_back(b.buffer->native());
    }

    ::Wgpu::ComputePass pass{commands, cached.shaderDesc.label};
    pass.setPipeline(*cached.pipeline);
    pass.setBindings(0, *cached.bindingSet, dynamicOffsets);
    pass.dispatchCovering(count, cached.workgroup);
}

void WgpuPass::dispatchRaw(const ::Wgpu::ShaderSpec& spec, uint64_t count, std::span<const WgpuDispatchArg> args) {
    auto& cached = executor_.getOrCreatePipeline(spec);
    executor_.dispatch(cached, commands_, count, args);
}

Transfer::Completion WgpuExecutor::execute(const ImplEntry& impl, std::string_view /*opPath*/, size_t part,
                                           Data::PartMeta meta, std::span<const ExecArg> args) {
    auto* payload = static_cast<const Detail::WgpuPayload*>(impl.backendPayload.get());
    if (!payload || !payload->invoker) throw Error("WGPU implementation '{}' has no invoker", impl.variant);

    ::Wgpu::CommandList commands{device_};
    std::vector<WgpuArgBinding> bindings(args.size());
    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.writeLease && a.readLease) {
            // CoW-откат для ReadWrite на GPU: копируем исходную версию в новый буфер до ядра.
            const auto& srcBuf = Transfer::Wgpu::buffer(*a.readLease);
            auto& dstBuf = Transfer::Wgpu::buffer(*a.writeLease);
            const uint64_t copyBytes = std::min(srcBuf.size(), dstBuf.size());
            wgpuCommandEncoderCopyBufferToBuffer(commands.encoder(), srcBuf.native(), 0, dstBuf.native(), 0, copyBytes);
        }
        if (a.writeLease) {
            const auto layout = a.writeLease->storage().layout();
            bindings[i] = {.buffer = &Transfer::Wgpu::buffer(*a.writeLease),
                           .layout = layout,
                           .meta = a.meta,
                           .uniformBytes = layout.bytes};
        } else if (a.readLease) {
            const auto layout = a.readLease->storage().layout();
            bindings[i] = {.buffer = &Transfer::Wgpu::buffer(*a.readLease),
                           .layout = layout,
                           .meta = a.meta,
                           .uniformBytes = layout.bytes};
        }
    }

    WgpuPass pass{*this, commands, part, meta};
    payload->invoker(payload->rawFn, pass, bindings.data());

    auto source = std::make_shared<Async::CompletionSource>();
    commands.submit();
    device_.onSubmittedWorkDone([source](std::exception_ptr error) {
        if (error)
            source->fail(std::move(error));
        else
            source->succeed();
    });
    return source->completion();
}

} // namespace Compute
