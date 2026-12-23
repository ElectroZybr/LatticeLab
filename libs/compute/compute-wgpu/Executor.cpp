#include "Executor.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <transfer-wgpu/Storage.hpp>
#include <wgpu/ComputePass.hpp>
#include <wgpu/Kernel.hpp>

namespace Compute {
namespace {
using Error = Lattice::Exception<WgpuExecutor>;
constexpr size_t kInlineArgs = 16;
constexpr size_t kInlineParts = 32;
constexpr uint32_t kMaxRingSlots = 65536;

struct ReduceInfo {
    uint32_t count = 0;
    uint32_t op = 0;
    uint32_t pad0 = 0;
    uint32_t pad1 = 0;
};

struct FillInfo {
    uint32_t count = 0;
    uint32_t fillBits = 0;
    uint32_t pad0 = 0;
    uint32_t pad1 = 0;
};

constexpr uint32_t kOpSum = 1;
constexpr uint32_t kOpMin = 2;
constexpr uint32_t kOpMax = 3;

const ::Wgpu::ShaderSpec kFillF32Shader{
    .moduleDir = COMPUTE_SHADERS,
    .file = "FillF32.wgsl",
    .entry = "main",
    .workgroupSize = 64,
};

const ::Wgpu::ShaderSpec kReduceF32Shader{
    .moduleDir = COMPUTE_SHADERS,
    .file = "ReduceF32.wgsl",
    .entry = "main",
    .workgroupSize = 64,
    .constants = {{"OP_SUM", kOpSum}, {"OP_MIN", kOpMin}, {"OP_MAX", kOpMax}},
};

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
        : slotSize(slotSize), entry(std::string(spec.entry)), shaderDesc(spec.load()),
          entries(::Wgpu::computeBindings(shaderDesc.source)),
          workgroup(::Wgpu::workgroupSize(shaderDesc.source, entry)) {
        const auto errorsBefore = ::Wgpu::errorCount();
        shader = std::make_unique<::Wgpu::Shader>(device, shaderDesc);
        if (::Wgpu::errorCount() != errorsBefore)
            throw Error("{}: GPU rejected shader '{}'", spec.cacheKey(), shaderDesc.label);
    }

    void ensurePipeline(::Wgpu::Device& device, std::span<const uint8_t> isDynamic, std::string_view label) {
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
                if (dynamicFlags[i] != 0)
                    throw Error("{}: inline uniform passed to non-uniform binding {}", label, layoutEntries[i].binding);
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
        pipeline = std::make_unique<::Wgpu::ComputePipeline>(
            device, *shader,
            ::Wgpu::ComputePipelineDesc{.layouts = {layout.get()}, .entry = entry, .label = std::string(label)});
        if (::Wgpu::errorCount() != errorsBefore) throw Error("{}: GPU rejected compute pipeline", label);
    }

    uint32_t slotSize = 256;
    std::string entry;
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
    std::shared_ptr<::Wgpu::Buffer> ring;
    uint32_t ringSlots = 256;
    uint32_t ringCursor = 0;
    uint32_t ringBatchUsed = 0;
    std::unique_ptr<::Wgpu::Timer> timer;
    bool timingBatchActive = false;
    bool timingCurrentOp = false;
    uint32_t currentOpId = 0;
};

WgpuExecutor::WgpuExecutor(Machine::GpuDevice& device) : WgpuExecutor(device.device(), device.memory()) {}

WgpuExecutor::WgpuExecutor(::Wgpu::Device& device, Transfer::DomainAPI& memory)
    : device_(device), memory_(memory),
      uniformAlignment_(std::max<uint32_t>(256, device.limits().minUniformBufferOffsetAlignment)),
      state_(std::make_unique<State>()) {
    state_->ring = std::make_shared<::Wgpu::Buffer>(
        device_, ::Wgpu::BufferDesc{.size = size_t(uniformAlignment_) * state_->ringSlots,
                                    .usage = ::Wgpu::BufferUsage::Uniform | ::Wgpu::BufferUsage::CopyDestination,
                                    .label = "Compute/uniform-ring"});
    if (device_.has(::Wgpu::Feature::Timestamps))
        state_->timer = std::make_unique<::Wgpu::Timer>(device_, 1024, "Compute/timer");
}

WgpuExecutor::~WgpuExecutor() {
    if (state_) device_.wait();
    state_.reset();
}

void WgpuExecutor::serve() {}

void WgpuExecutor::wait() {
    device_.wait();
    if (state_ && state_->ringBatchUsed == 0) state_->ringCursor = 0;
}

bool WgpuExecutor::supportsHardwareTimings() const noexcept {
    return state_ && state_->timer && state_->timer->available();
}

void WgpuExecutor::beginTimingBatch() {
    if (!supportsHardwareTimings()) return;
    state_->timingBatchActive = true;
    state_->timingCurrentOp = false;
}

void WgpuExecutor::setNextOpTiming(uint32_t opId, bool enabled) {
    if (!state_) return;
    state_->currentOpId = opId;
    state_->timingCurrentOp = enabled && state_->timingBatchActive;
}

std::vector<OpTimingSpan> WgpuExecutor::readTimingBatch() {
    std::vector<OpTimingSpan> out;
    if (!state_ || !state_->timingBatchActive) return out;
    state_->timingBatchActive = false;
    state_->timingCurrentOp = false;
    if (!state_->timer || !state_->timer->available()) return out;
    const auto intervals = state_->timer->read();
    out.reserve(intervals.size());
    for (const auto& iv : intervals) {
        if (iv.count == 0) continue;
        uint32_t id = 0;
        const auto [ptr, ec] = std::from_chars(iv.name.data(), iv.name.data() + iv.name.size(), id);
        if (ec != std::errc{} || ptr != iv.name.data() + iv.name.size()) continue;
        out.push_back(
            {.opId = id, .startUs = iv.startNs * 1e-3, .endUs = iv.endNs * 1e-3, .durUs = iv.nanoseconds * 1e-3});
    }
    return out;
}

void WgpuExecutor::writeBytes(Transfer::WriteLease& dst, std::span<const std::byte> src) {
    auto& buf = Transfer::Wgpu::buffer(dst);
    const size_t aligned = (src.size() + 3u) & ~size_t{3u};
    if (aligned > buf.size()) throw Error("writeBytes {} bytes exceeds GPU buffer size {}", aligned, buf.size());
    if (aligned == src.size() && (buf.size() == aligned || buf.size() > 4096)) {
        device_.writeBuffer(buf, 0, src);
        return;
    }
    const size_t targetSize = buf.size() <= 4096 ? buf.size() : aligned;
    std::vector<std::byte> padded(targetSize, std::byte{0});
    if (!src.empty()) std::memcpy(padded.data(), src.data(), src.size());
    device_.writeBuffer(buf, 0, padded);
}

void WgpuExecutor::readBytes(const Transfer::ReadLease& src, std::span<std::byte> dst) {
    if (dst.empty()) return;
    auto& buf = const_cast<::Wgpu::Buffer&>(Transfer::Wgpu::buffer(src));
    const size_t aligned = (dst.size() + 3u) & ~size_t{3u};
    if (aligned > buf.size()) throw Error("readBytes {} bytes exceeds GPU buffer size {}", aligned, buf.size());
    if (aligned == dst.size()) {
        device_.readBuffer(buf, 0, dst);
        return;
    }
    std::vector<std::byte> padded(aligned);
    device_.readBuffer(buf, 0, padded);
    std::memcpy(dst.data(), padded.data(), dst.size());
}

void WgpuExecutor::warmup(const ImplEntry& impl, std::string_view /*opPath*/) {
    auto* payload = static_cast<const Detail::WgpuPayload*>(impl.backendPayload.get());
    if (!payload) return;
    for (const auto* spec : payload->warmupSpecs) {
        if (spec) (void)getOrCreatePipeline(*spec);
    }
}

WgpuExecutor::RingSlice WgpuExecutor::writeRingUniform(::Wgpu::CommandList& commands, std::span<const std::byte> data) {
    if (data.size() > uniformAlignment_)
        throw Error("inline uniform of {} bytes exceeds ring slot size {}", data.size(), uniformAlignment_);
    if (state_->ringCursor >= state_->ringSlots) {
        if (state_->ringBatchUsed == 0) {
            wait();
            state_->ringCursor = 0;
        } else {
            // Текущий CommandList ещё не отправлен: нельзя перезаписывать его слоты — растим кольцо.
            if (state_->ringSlots >= kMaxRingSlots)
                throw Error("uniform ring exhausted within a single CommandList ({} slots)", state_->ringSlots);
            commands.keepAlive(state_->ring);
            state_->ringSlots = std::min(state_->ringSlots * 2u, kMaxRingSlots);
            state_->ring = std::make_shared<::Wgpu::Buffer>(
                device_,
                ::Wgpu::BufferDesc{.size = size_t(uniformAlignment_) * state_->ringSlots,
                                   .usage = ::Wgpu::BufferUsage::Uniform | ::Wgpu::BufferUsage::CopyDestination,
                                   .label = "Compute/uniform-ring"});
            state_->ringCursor = 0;
            state_->ringBatchUsed = 0;
        }
    }
    const uint32_t offset = state_->ringCursor++ * uniformAlignment_;
    ++state_->ringBatchUsed;
    const size_t aligned = (data.size() + 3u) & ~size_t{3u};
    if (aligned == data.size()) {
        device_.writeBuffer(*state_->ring, offset, data);
    } else {
        std::array<std::byte, 256> smallPad{};
        if (aligned <= smallPad.size()) {
            if (!data.empty()) std::memcpy(smallPad.data(), data.data(), data.size());
            device_.writeBuffer(*state_->ring, offset, {smallPad.data(), aligned});
        } else {
            std::vector<std::byte> padded(aligned, std::byte{0});
            std::memcpy(padded.data(), data.data(), data.size());
            device_.writeBuffer(*state_->ring, offset, padded);
        }
    }
    return {.buffer = state_->ring.get(), .offset = offset, .slotSize = uniformAlignment_};
}

WgpuExecutor::CachedPipeline& WgpuExecutor::getOrCreatePipeline(const ::Wgpu::ShaderSpec& spec) {
    const std::string key = spec.cacheKey() + "#" + std::string(spec.entry);
    if (const auto it = state_->pipelines.find(key); it != state_->pipelines.end()) return *it->second;
    auto entry = std::make_unique<CachedPipeline>(device_, spec, uniformAlignment_);
    auto& ref = *entry;
    state_->pipelines.emplace(key, std::move(entry));
    return ref;
}

void WgpuExecutor::dispatch(CachedPipeline& cached, ::Wgpu::CommandList& commands, uint64_t count,
                            std::span<const WgpuDispatchArg> args) {
    if (args.size() != cached.entries.size())
        throw Error("{}: {} arguments for {} shader bindings", cached.shaderDesc.label, args.size(),
                    cached.entries.size());

    std::array<uint8_t, kInlineArgs> inlineDynamic{};
    std::array<::Wgpu::Binding, kInlineArgs> inlineBindings{};
    std::array<uint32_t, kInlineArgs> inlineOffsets{};
    std::vector<uint8_t> heapDynamic;
    std::vector<::Wgpu::Binding> heapBindings;
    std::vector<uint32_t> heapOffsets;

    uint8_t* isDynamic = inlineDynamic.data();
    ::Wgpu::Binding* bindings = inlineBindings.data();
    uint32_t* dynamicOffsets = inlineOffsets.data();
    if (args.size() > kInlineArgs) {
        heapDynamic.assign(args.size(), 0);
        heapBindings.resize(args.size());
        heapOffsets.reserve(args.size());
        isDynamic = heapDynamic.data();
        bindings = heapBindings.data();
    }
    size_t dynCount = 0;

    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        const uint32_t bindIdx = cached.entries[i].binding;
        if (a.isInlineUniform) {
            const auto slice = writeRingUniform(commands, a.inlineData());
            isDynamic[i] = 1;
            // Для dynamic offset в WebGPU `size` обязан быть размером окна (slotSize), а не всего кольца.
            bindings[i] = {.binding = bindIdx, .buffer = slice.buffer, .offset = 0, .size = slice.slotSize};
            if (args.size() > kInlineArgs)
                heapOffsets.push_back(slice.offset);
            else
                dynamicOffsets[dynCount++] = slice.offset;
        } else {
            isDynamic[i] = 0;
            const uint64_t sz = a.size ? a.size : a.buffer->size();
            bindings[i] = {.binding = bindIdx, .buffer = a.buffer, .offset = a.offset, .size = sz};
        }
    }

    const std::span<const uint8_t> dynSpan{isDynamic, args.size()};
    const std::span<const ::Wgpu::Binding> bindSpan{bindings, args.size()};
    const std::span<const uint32_t> offSpan = args.size() > kInlineArgs
                                                  ? std::span<const uint32_t>(heapOffsets)
                                                  : std::span<const uint32_t>(dynamicOffsets, dynCount);

    cached.ensurePipeline(device_, dynSpan, cached.shaderDesc.label);
    if (!cached.bindingSet || !sameBindings(cached.bound, cached.natives, bindSpan)) {
        cached.bindingSet.reset();
        cached.bindingSet = std::make_unique<::Wgpu::BindingSet>(device_, *cached.layout, bindSpan);
        cached.bound.assign(bindSpan.begin(), bindSpan.end());
        cached.natives.clear();
        for (const auto& b : bindSpan) cached.natives.push_back(b.buffer->native());
    }

    ::Wgpu::Timer* activeTimer =
        (state_->timingBatchActive && state_->timingCurrentOp && state_->timer && state_->timer->available())
            ? state_->timer.get()
            : nullptr;
    const std::string passLabel = activeTimer ? std::to_string(state_->currentOpId) : cached.shaderDesc.label;
    ::Wgpu::ComputePass pass{commands, passLabel, activeTimer};
    pass.setPipeline(*cached.pipeline);
    pass.setBindings(0, *cached.bindingSet, offSpan);
    pass.dispatchCovering(count, cached.workgroup);
}

void WgpuPass::dispatchRaw(const ::Wgpu::ShaderSpec& spec, uint64_t count, std::span<const WgpuDispatchArg> args) {
    auto& cached = executor_.getOrCreatePipeline(spec);
    executor_.dispatch(cached, commands_, count, args);
}

Transfer::Completion WgpuExecutor::reduceBuffer(ReduceOp op, const Transfer::ReadLease& src, Transfer::WriteLease& dst,
                                                uint64_t dataBytes) {
    const auto& srcBuf = Transfer::Wgpu::buffer(src);
    auto& dstBuf = Transfer::Wgpu::buffer(dst);
    const uint64_t bytes = std::min({uint64_t(srcBuf.size()), uint64_t(dstBuf.size()), dataBytes});
    const uint64_t count = bytes / sizeof(float);
    if (count == 0) return {};

    state_->ringBatchUsed = 0;
    ::Wgpu::CommandList commands{device_};
    WgpuPass pass{*this, commands, 0, {}};
    const uint32_t opCode = op == ReduceOp::Sum ? kOpSum : (op == ReduceOp::Min ? kOpMin : kOpMax);
    pass.dispatch(kReduceF32Shader, count, dstBuf, srcBuf, ReduceInfo{uint32_t(count), opCode, 0u, 0u});

    commands.submit();
    return {};
}

Transfer::Completion WgpuExecutor::execute(const ImplEntry& impl, std::string_view /*opPath*/, size_t part,
                                           Data::PartMeta meta, std::span<const ExecArg> args) {
    auto* payload = static_cast<const Detail::WgpuPayload*>(impl.backendPayload.get());
    if (!payload || !payload->invoker) throw Error("WGPU implementation '{}' has no invoker", impl.variant);

    state_->ringBatchUsed = 0;
    ::Wgpu::CommandList commands{device_};
    std::array<WgpuArgBinding, kInlineArgs> inlineBindings{};
    std::vector<WgpuArgBinding> heapBindings;
    WgpuArgBinding* bindings = inlineBindings.data();
    if (args.size() > kInlineArgs) {
        heapBindings.resize(args.size());
        bindings = heapBindings.data();
    }

    size_t totalAllParts = 0;
    size_t totalEdges = 0;
    for (const auto& a : args) {
        totalAllParts += a.allParts.size();
        totalEdges += a.edgeBindings.size();
    }
    std::array<WgpuPartBinding, kInlineParts> inlineParts{};
    std::vector<WgpuPartBinding> heapParts;
    WgpuPartBinding* partBindings = inlineParts.data();
    if (totalAllParts > kInlineParts) {
        heapParts.resize(totalAllParts);
        partBindings = heapParts.data();
    }
    std::array<WgpuEdgeBinding, kInlineParts> inlineEdges{};
    std::vector<WgpuEdgeBinding> heapEdges;
    WgpuEdgeBinding* edgeBindings = inlineEdges.data();
    if (totalEdges > kInlineParts) {
        heapEdges.resize(totalEdges);
        edgeBindings = heapEdges.data();
    }
    size_t partCursor = 0;
    size_t edgeCursor = 0;

    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if (a.desc.scope == Scope::Outgoing || a.desc.scope == Scope::Incoming) {
            const size_t offset = edgeCursor;
            for (const auto& eb : a.edgeBindings) {
                const ::Wgpu::Buffer* buf = nullptr;
                uint64_t bytes = 0;
                if (eb.writeLease) {
                    buf = &Transfer::Wgpu::buffer(*eb.writeLease);
                    bytes = eb.writeLease->storage().layout().bytes;
                } else if (eb.readLease) {
                    buf = &Transfer::Wgpu::buffer(*eb.readLease);
                    bytes = eb.readLease->storage().layout().bytes;
                }
                edgeBindings[edgeCursor++] = {.edgeId = eb.edgeId,
                                              .from = eb.from,
                                              .to = eb.to,
                                              .tag = eb.tag,
                                              .buffer = buf,
                                              .bytes = bytes,
                                              .actualBytes = eb.actualBytes};
            }
            bindings[i] = {.resourcePart = a.resourcePart,
                           .userObj = a.userObj,
                           .edgeBindings = {edgeBindings + offset, a.edgeBindings.size()}};
            continue;
        }
        if (!a.allParts.empty()) {
            const size_t offset = partCursor;
            for (const auto& pb : a.allParts) {
                partBindings[partCursor++] = {.buffer = &Transfer::Wgpu::buffer(*pb.readLease),
                                              .layout = pb.readLease->storage().layout(),
                                              .meta = pb.meta};
            }
            bindings[i] = {.resourcePart = a.resourcePart,
                           .userObj = a.userObj,
                           .allParts = {partBindings + offset, a.allParts.size()}};
            continue;
        }
        if (a.writeLease && a.readLease) {
            const auto& srcBuf = Transfer::Wgpu::buffer(*a.readLease);
            auto& dstBuf = Transfer::Wgpu::buffer(*a.writeLease);
            const uint64_t limit = a.writeTableHeader ? std::min(uint64_t(dstBuf.size()), a.dataBytes) : dstBuf.size();
            const uint64_t copyBytes = (std::min(uint64_t(srcBuf.size()), limit) + 3u) & ~uint64_t{3u};
            wgpuCommandEncoderCopyBufferToBuffer(commands.encoder(), srcBuf.native(), 0, dstBuf.native(), 0, copyBytes);
        }
        if (a.writeLease) {
            auto& dstBuf = Transfer::Wgpu::buffer(*a.writeLease);
            if (a.initReduce == ReduceOp::Sum) {
                const uint64_t clearBytes =
                    a.writeTableHeader ? ((std::min(uint64_t(dstBuf.size()), a.dataBytes) + 3u) & ~uint64_t{3u})
                                       : dstBuf.size();
                wgpuCommandEncoderClearBuffer(commands.encoder(), dstBuf.native(), 0, clearBytes);
            } else if (a.initReduce == ReduceOp::Min || a.initReduce == ReduceOp::Max) {
                const uint64_t count = std::min(uint64_t(dstBuf.size()), a.dataBytes) / sizeof(float);
                if (count > 0) {
                    const float fill = a.initReduce == ReduceOp::Min ? std::numeric_limits<float>::infinity()
                                                                     : -std::numeric_limits<float>::infinity();
                    WgpuPass initPass{*this, commands, part, meta};
                    initPass.dispatch(kFillF32Shader, count, dstBuf,
                                      FillInfo{uint32_t(count), std::bit_cast<uint32_t>(fill), 0u, 0u});
                }
            }
            const auto layout = a.writeLease->storage().layout();
            bindings[i] = {.buffer = &dstBuf,
                           .layout = layout,
                           .resourcePart = a.resourcePart,
                           .meta = a.meta,
                           .outMeta = a.outMeta,
                           .uniformBytes = layout.bytes,
                           .userObj = a.userObj};
        } else if (a.readLease) {
            const auto layout = a.readLease->storage().layout();
            bindings[i] = {.buffer = &Transfer::Wgpu::buffer(*a.readLease),
                           .layout = layout,
                           .resourcePart = a.resourcePart,
                           .meta = a.meta,
                           .uniformBytes = layout.bytes,
                           .userObj = a.userObj};
        }
    }

    WgpuPass pass{*this, commands, part, meta};
    payload->invoker(payload->rawFn, pass, bindings);

    // Обновляем 64-байтный `FieldSchema::Header` для совместимости с `Data::Cpu::grow` / `FieldInput`.
    for (const auto& a : args) {
        if (!a.writeLease || !a.writeTableHeader) continue;
        auto& dstBuf = Transfer::Wgpu::buffer(*a.writeLease);
        if (dstBuf.size() < a.dataBytes + sizeof(Data::FieldSchema::Header)) continue;
        Data::FieldSchema::Header hdr = a.tableHeader;
        hdr.rows = a.outMeta ? a.outMeta->total : a.meta.total;
        device_.writeBuffer(dstBuf, a.dataBytes, std::as_bytes(std::span{&hdr, 1}));
    }

    commands.submit();
    return {};
}

} // namespace Compute
