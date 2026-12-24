#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <glm/vec2.hpp>
#include <webgpu/webgpu.h>
#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>
#include <wgui/FrameSource.hpp>

#include "platform/Buffers.hpp"

/// Frames for a page in GPU buffers it imports without a copy: a few buffers of the frame size, Dawn draws into one
/// that is free (copies the rendered texture), the end of its work is a fence polled on later ticks, then the frame
/// goes to the page, which gives the buffer back when it no longer shows it. Host thread only.
class SharedRing final {
public:
    /// None when the OS or the device has no shareable buffers.
    static std::unique_ptr<SharedRing> create(Wgpu::Device& device);
    ~SharedRing();
    SharedRing(const SharedRing&) = delete;
    SharedRing& operator=(const SharedRing&) = delete;

    /// A new stream (of a new size or the same): frames pushed before are not handed; buffers of an old size are
    /// dropped as the page gives them back.
    void resize(glm::uvec2 size);
    /// Copy `texture` (BGRA8 of the ring size) into a free buffer; false when none is free.
    bool push(Wgpu::Texture& texture, uint64_t number);
    /// The oldest pushed frame whose GPU work is done (waiting up to `timeoutMs` for it); handed once.
    std::optional<FrameSourceAPI::Frame> ready(int timeoutMs = 0);
    void released(uint32_t buffer);
    /// No GPU work in flight into the buffers.
    bool idle() const;
    /// At least one non-stale buffer is currently drawing on the GPU.
    bool hasDrawing() const;
    /// No buffer of the current size could be made: frames go copied instead.
    bool failed() const noexcept { return failed_; }

private:
    enum class State : uint8_t { Free, Drawing, WithPage };
    struct Buffer {
        Platform::SharedBuffer memory;
        WGPUSharedTextureMemory shared = nullptr;
        WGPUTexture texture = nullptr;
        uint32_t id = 0;
        uint32_t generation = 0;
        State state = State::Free;
        int fence = -1;     // end of the copy into it, while Drawing
        bool stale = false; // pushed for a stream before the last resize: freed, not handed
        uint64_t number = 0;
    };

    SharedRing(Wgpu::Device& device, std::unique_ptr<Platform::BufferAllocator> allocator,
               std::vector<uint64_t> modifiers);
    void recycle();
    Buffer* freeBuffer();
    bool import(Buffer& buffer);
    bool writable(Buffer& buffer);
    bool beginAccess(Buffer& buffer);
    int endAccess(Buffer& buffer); // -2 on failure
    void drop(Buffer& buffer);

    Wgpu::Device& device_;
    std::unique_ptr<Platform::BufferAllocator> allocator_;
    std::vector<uint64_t> modifiers_;
    std::vector<Buffer> buffers_;
    std::unique_ptr<Wgpu::Buffer> probe_; // a pixel read back from a new buffer
    glm::uvec2 size_{};
    uint32_t generation_ = 0;
    bool failed_ = false;
};
