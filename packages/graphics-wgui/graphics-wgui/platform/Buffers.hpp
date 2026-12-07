#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>

// GPU buffers that another process can import (on Linux dmabufs from GBM). The adapter of the OS is chosen in
// Buffers.cpp; on an OS without one there is no allocator and frames go as pixels.
namespace Platform {

struct SharedBuffer {
    int fd = -1; // owned by the allocator until free()
    uint32_t stride = 0;
    uint32_t offset = 0;
    uint64_t modifier = 0;
    void* object = nullptr; // the allocator's own
};

class BufferAllocator {
public:
    virtual ~BufferAllocator() = default;
    // A BGRA8 buffer of the size with one of the modifiers; none when the device cannot make it.
    virtual std::optional<SharedBuffer> allocate(uint32_t width, uint32_t height,
                                                 std::span<const uint64_t> modifiers) = 0;
    virtual void free(SharedBuffer& buffer) = 0;
};

// Null on an OS or a machine without such buffers.
std::unique_ptr<BufferAllocator> createBufferAllocator();

// Whether a fence fd (sync file) is signaled, without waiting longer than `timeoutMs`.
bool signaled(int fence, int timeoutMs = 0);
void closeHandle(int fd);
int duplicateHandle(int fd);

}
