#include "Buffers.hpp"

#include "Platform.hpp"

namespace Platform {
std::unique_ptr<BufferAllocator> createBufferAllocator() { return createAllocator(); }
bool signaled(int fence, int timeoutMs) { return fenceSignaled(fence, timeoutMs); }
void closeHandle(int fd) { closeFd(fd); }
int duplicateHandle(int fd) { return dupFd(fd); }
}
