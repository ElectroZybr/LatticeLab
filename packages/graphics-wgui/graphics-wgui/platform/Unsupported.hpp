#pragma once

// No shareable GPU buffers on this OS yet: frames go as pixels.
#include "Buffers.hpp"

namespace Platform {
inline std::unique_ptr<BufferAllocator> createAllocator() { return nullptr; }
inline bool fenceSignaled(int, int) { return true; }
inline void closeFd(int) {}
inline int dupFd(int) { return -1; }
}
