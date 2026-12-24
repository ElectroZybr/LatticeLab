#include "SharedRing.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <utility>
#include <lattice-tools/Exception.hpp>
#include <wgpu/CommandList.hpp>

namespace {
constexpr size_t Buffers = 4;
constexpr uint32_t DrmFormatArgb8888 = 0x34325241; // 'AR24': BGRA8 in memory
// Buffer numbers are unique in the process: the page keeps the handles of every source by number.
std::atomic<uint32_t> nextId{1};

std::vector<uint64_t> drmModifiers(WGPUAdapter adapter) {
    WGPUDawnDrmFormatCapabilities drm{};
    drm.chain.sType = WGPUSType_DawnDrmFormatCapabilities;
    WGPUDawnFormatCapabilities capabilities{};
    capabilities.nextInChain = &drm.chain;
    std::vector<uint64_t> result;
    if (wgpuAdapterGetFormatCapabilities(adapter, WGPUTextureFormat_BGRA8Unorm, &capabilities) != WGPUStatus_Success)
        return result;
    for (size_t i = 0; i < drm.propertiesCount; ++i)
        if (drm.properties[i].modifierPlaneCount == 1) result.push_back(drm.properties[i].modifier);
    wgpuDawnDrmFormatCapabilitiesFreeMembers(drm);
    return result;
}
}

std::unique_ptr<SharedRing> SharedRing::create(Wgpu::Device& device) {
    const auto native = device.native();
    if (!wgpuDeviceHasFeature(native, WGPUFeatureName_SharedTextureMemoryDmaBuf) ||
        !wgpuDeviceHasFeature(native, WGPUFeatureName_SharedFenceSyncFD) ||
        !wgpuDeviceHasFeature(native, WGPUFeatureName_DawnDrmFormatCapabilities))
        return nullptr;
    auto modifiers = drmModifiers(device.adapter());
    auto allocator = Platform::createBufferAllocator();
    if (modifiers.empty() || !allocator) return nullptr;
    return std::unique_ptr<SharedRing>(new SharedRing(device, std::move(allocator), std::move(modifiers)));
}

SharedRing::SharedRing(Wgpu::Device& device, std::unique_ptr<Platform::BufferAllocator> allocator,
                       std::vector<uint64_t> modifiers)
    : device_(device), allocator_(std::move(allocator)), modifiers_(std::move(modifiers)) {}

SharedRing::~SharedRing() {
    for (auto& buffer : buffers_) drop(buffer);
}

// The copy into a buffer in flight is waited for, not cut: its memory is freed next.
void SharedRing::drop(Buffer& buffer) {
    if (buffer.state == State::Drawing && buffer.fence >= 0) Platform::signaled(buffer.fence, 1000);
    if (buffer.fence >= 0) Platform::closeHandle(buffer.fence);
    if (buffer.texture) wgpuTextureRelease(buffer.texture);
    if (buffer.shared) wgpuSharedTextureMemoryRelease(buffer.shared);
    allocator_->free(buffer.memory);
    buffer = {};
}

void SharedRing::resize(glm::uvec2 size) {
    // A frame pushed for the stream before is older than anything the page shows now: it goes back unhanded.
    for (auto& buffer : buffers_)
        if (buffer.state == State::Drawing) buffer.stale = true;
    if (size == size_) return;
    size_ = size;
    ++generation_;
    // Buffers in flight or held by the page stay until their fence signals or the page returns them.
    std::erase_if(buffers_, [&](Buffer& buffer) {
        if (buffer.state != State::Free) return false;
        drop(buffer);
        return true;
    });
}

// Stale buffers whose copy is done are free again (or dropped if from an older size).
void SharedRing::recycle() {
    for (auto it = buffers_.begin(); it != buffers_.end();) {
        if (it->state != State::Drawing || !it->stale) {
            ++it;
            continue;
        }
        if (it->fence >= 0 && !Platform::signaled(it->fence)) {
            ++it;
            continue;
        }
        if (it->fence >= 0) Platform::closeHandle(std::exchange(it->fence, -1));
        it->stale = false;
        if (it->generation != generation_) {
            drop(*it);
            it = buffers_.erase(it);
            continue;
        }
        it->state = State::Free;
        ++it;
    }
}

SharedRing::Buffer* SharedRing::freeBuffer() {
    recycle();
    for (auto& buffer : buffers_)
        if (buffer.state == State::Free && buffer.generation == generation_) return &buffer;
    const auto current = std::ranges::count(buffers_, generation_, &Buffer::generation);
    if (size_t(current) >= Buffers || !size_.x || !size_.y) return nullptr;

    Buffer buffer;
    const auto memory = allocator_->allocate(size_.x, size_.y, modifiers_);
    if (!memory) {
        failed_ = current == 0;
        return nullptr;
    }
    buffer.memory = *memory;
    // The first import of a fresh GBM buffer (NVIDIA) may give a texture that takes no writes, with no error; importing
    // the same dmabuf again helps.
    for (int attempt = 0; !import(buffer) || !writable(buffer); ++attempt)
        if (attempt == 2) {
            drop(buffer);
            failed_ = current == 0;
            return nullptr;
        }
    buffer.id = nextId++;
    buffer.generation = generation_;
    buffers_.push_back(buffer);
    return &buffers_.back();
}

bool SharedRing::import(Buffer& buffer) {
    if (buffer.texture) wgpuTextureRelease(std::exchange(buffer.texture, nullptr));
    if (buffer.shared) wgpuSharedTextureMemoryRelease(std::exchange(buffer.shared, nullptr));
    WGPUSharedTextureMemoryDmaBufPlane plane{buffer.memory.fd, buffer.memory.offset, buffer.memory.stride};
    WGPUSharedTextureMemoryDmaBufDescriptor dma{};
    dma.chain.sType = WGPUSType_SharedTextureMemoryDmaBufDescriptor;
    dma.size = {size_.x, size_.y, 1};
    dma.drmFormat = DrmFormatArgb8888;
    dma.drmModifier = buffer.memory.modifier;
    dma.planeCount = 1;
    dma.planes = &plane;
    WGPUSharedTextureMemoryDescriptor descriptor{};
    descriptor.nextInChain = &dma.chain;
    descriptor.label = {"frames/shared", WGPU_STRLEN};
    buffer.shared = wgpuDeviceImportSharedTextureMemory(device_.native(), &descriptor);
    buffer.texture = buffer.shared ? wgpuSharedTextureMemoryCreateTexture(buffer.shared, nullptr) : nullptr;
    return buffer.texture != nullptr;
}

// One pixel written and read back, waiting for the GPU: once per new buffer.
bool SharedRing::writable(Buffer& buffer) {
    if (!beginAccess(buffer)) return false;
    constexpr uint32_t Probe = 0x5a3c96ff;
    WGPUTexelCopyTextureInfo pixel{};
    pixel.texture = buffer.texture;
    const WGPUTexelCopyBufferLayout packed{.offset = 0, .bytesPerRow = 4, .rowsPerImage = 1};
    const WGPUExtent3D one{1, 1, 1};
    wgpuQueueWriteTexture(device_.queue(), &pixel, &Probe, sizeof(Probe), &packed, &one);
    if (!probe_)
        probe_ = std::make_unique<Wgpu::Buffer>(
            device_, Wgpu::BufferDesc{.size = Wgpu::CommandList::RowAlignment,
                                      .usage = Wgpu::BufferUsage::MapRead | Wgpu::BufferUsage::CopyDestination,
                                      .label = "frames/probe"});
    Wgpu::CommandList commands{device_};
    WGPUTexelCopyBufferInfo into{};
    into.buffer = probe_->native();
    into.layout = {.offset = 0, .bytesPerRow = Wgpu::CommandList::RowAlignment, .rowsPerImage = 1};
    wgpuCommandEncoderCopyTextureToBuffer(commands.encoder(), &pixel, &into, &one);
    commands.submit();
    const int fence = endAccess(buffer);
    if (fence >= 0) Platform::closeHandle(fence);

    uint32_t read = 0;
    bool done = false;
    device_.mapReadAsync(
        *probe_, sizeof(read), [&](std::span<const std::byte> data) { std::memcpy(&read, data.data(), sizeof(read)); },
        [&](std::exception_ptr) { done = true; });
    while (!done) {
        device_.wait();
        device_.serve();
    }
    return read == Probe;
}

bool SharedRing::beginAccess(Buffer& buffer) {
    WGPUSharedTextureMemoryVkImageLayoutBeginState layout{};
    layout.chain.sType = WGPUSType_SharedTextureMemoryVkImageLayoutBeginState;
    WGPUSharedTextureMemoryBeginAccessDescriptor begin{};
    begin.nextInChain = &layout.chain;
    return wgpuSharedTextureMemoryBeginAccess(buffer.shared, buffer.texture, &begin) == WGPUStatus_Success;
}

// The sync fd that signals the end of the work submitted in the access, or -1.
int SharedRing::endAccess(Buffer& buffer) {
    WGPUSharedTextureMemoryVkImageLayoutEndState layout{};
    layout.chain.sType = WGPUSType_SharedTextureMemoryVkImageLayoutEndState;
    WGPUSharedTextureMemoryEndAccessState end{};
    end.nextInChain = &layout.chain;
    if (wgpuSharedTextureMemoryEndAccess(buffer.shared, buffer.texture, &end) != WGPUStatus_Success) return -2;
    int fence = -1;
    for (size_t i = 0; i < end.fenceCount && fence < 0; ++i) {
        WGPUSharedFenceSyncFDExportInfo sync{};
        sync.chain.sType = WGPUSType_SharedFenceSyncFDExportInfo;
        WGPUSharedFenceExportInfo exported{};
        exported.nextInChain = &sync.chain;
        wgpuSharedFenceExportInfo(end.fences[i], &exported);
        // The fence keeps its own fd: ours lives until the frame is handed out.
        if (exported.type == WGPUSharedFenceType_SyncFD && sync.handle >= 0)
            fence = Platform::duplicateHandle(sync.handle);
    }
    wgpuSharedTextureMemoryEndAccessStateFreeMembers(end);
    return fence;
}

bool SharedRing::push(Wgpu::Texture& texture, uint64_t number) {
    Buffer* buffer = freeBuffer();
    if (!buffer || !beginAccess(*buffer)) return false;
    Wgpu::CommandList commands{device_};
    WGPUTexelCopyTextureInfo source{};
    source.texture = texture.native();
    WGPUTexelCopyTextureInfo target{};
    target.texture = buffer->texture;
    const WGPUExtent3D extent{size_.x, size_.y, 1};
    wgpuCommandEncoderCopyTextureToTexture(commands.encoder(), &source, &target, &extent);
    commands.submit();
    const int fence = endAccess(*buffer);
    if (fence == -2) return false;
    buffer->fence = fence;
    buffer->state = State::Drawing;
    buffer->number = number;
    return true;
}

std::optional<FrameSourceAPI::Frame> SharedRing::ready(int timeoutMs) {
    recycle();
    Buffer* oldest = nullptr;
    for (auto& buffer : buffers_)
        if (buffer.state == State::Drawing && !buffer.stale && (!oldest || buffer.number < oldest->number))
            oldest = &buffer;
    if (!oldest) return std::nullopt;
    // Without a fence the queue order is all there is: the page imports after the submit.
    if (oldest->fence >= 0) {
        if (!Platform::signaled(oldest->fence, timeoutMs)) return std::nullopt;
        Platform::closeHandle(oldest->fence);
        oldest->fence = -1;
    }
    oldest->state = State::WithPage;
    FrameSourceAPI::Frame frame;
    frame.width = size_.x;
    frame.height = size_.y;
    frame.number = oldest->number;
    frame.shared = {.handle = oldest->memory.fd,
                    .buffer = oldest->id,
                    .generation = oldest->generation,
                    .stride = oldest->memory.stride,
                    .offset = oldest->memory.offset,
                    .modifier = oldest->memory.modifier};
    return frame;
}

void SharedRing::released(uint32_t id) {
    const auto found = std::ranges::find(buffers_, id, &Buffer::id);
    if (found == buffers_.end() || found->state != State::WithPage) return;
    if (found->generation != generation_) {
        drop(*found);
        buffers_.erase(found);
        return;
    }
    found->state = State::Free;
}

bool SharedRing::idle() const {
    return std::ranges::none_of(buffers_, [](const Buffer& buffer) {
        return buffer.state == State::Drawing && buffer.fence >= 0 && !Platform::signaled(buffer.fence);
    });
}

bool SharedRing::hasDrawing() const {
    return std::ranges::any_of(buffers_,
                               [](const Buffer& buffer) { return buffer.state == State::Drawing && !buffer.stale; });
}
