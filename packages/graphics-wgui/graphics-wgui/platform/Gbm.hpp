#pragma once

// Linux: GBM on the render node allocates, sync files are polled. Included only by Buffers.cpp.
#include <fcntl.h>
#include <gbm.h>
#include <poll.h>
#include <unistd.h>

#include "Buffers.hpp"

namespace Platform {

class GbmAllocator final : public BufferAllocator {
public:
    static std::unique_ptr<BufferAllocator> create() {
        const int node = ::open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
        if (node < 0) return nullptr;
        gbm_device* device = gbm_create_device(node);
        if (!device) {
            ::close(node);
            return nullptr;
        }
        return std::unique_ptr<BufferAllocator>(new GbmAllocator(node, device));
    }

    ~GbmAllocator() override {
        gbm_device_destroy(device_);
        ::close(node_);
    }

    std::optional<SharedBuffer> allocate(uint32_t width, uint32_t height,
                                         std::span<const uint64_t> modifiers) override {
        gbm_bo* bo = gbm_bo_create_with_modifiers2(device_, width, height, GBM_FORMAT_ARGB8888, modifiers.data(),
                                                   uint32_t(modifiers.size()), GBM_BO_USE_RENDERING);
        if (!bo) return std::nullopt;
        if (gbm_bo_get_plane_count(bo) != 1) {
            gbm_bo_destroy(bo);
            return std::nullopt;
        }
        return SharedBuffer{.fd = gbm_bo_get_fd(bo),
                            .stride = gbm_bo_get_stride_for_plane(bo, 0),
                            .offset = gbm_bo_get_offset(bo, 0),
                            .modifier = gbm_bo_get_modifier(bo),
                            .object = bo};
    }

    void free(SharedBuffer& buffer) override {
        if (buffer.fd >= 0) ::close(buffer.fd);
        if (buffer.object) gbm_bo_destroy(static_cast<gbm_bo*>(buffer.object));
        buffer = {};
    }

private:
    GbmAllocator(int node, gbm_device* device) : node_(node), device_(device) {}

    int node_;
    gbm_device* device_;
};

inline std::unique_ptr<BufferAllocator> createAllocator() { return GbmAllocator::create(); }

inline bool fenceSignaled(int fence, int timeoutMs) {
    pollfd poll{fence, POLLIN, 0};
    return ::poll(&poll, 1, timeoutMs) > 0;
}

inline void closeFd(int fd) { ::close(fd); }
inline int dupFd(int fd) { return ::fcntl(fd, F_DUPFD_CLOEXEC, 0); }

}
