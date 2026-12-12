#pragma once

#include <cstdint>
#include <memory>

#include <webgpu/webgpu.h>
#include <wgpu/Device.hpp>
#include <wgpu/Types.hpp>

namespace Wgpu {

/// OS-level window handles a presentation surface is created from (no windowing-library dependency).
struct SurfaceHandle {
    enum class Kind { None, Win32, X11, Wayland, Cocoa, Metal };
    Kind kind = Kind::None;
    void* display = nullptr;
    void* window = nullptr;
    void* extra = nullptr;
    std::shared_ptr<void> owner;
};

/// Presentation surface of one native window over WebGPU.
class Surface final : Tracked {
public:
    Surface(Device& device, const SurfaceHandle& handle);
    ~Surface();

    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;

    TextureFormat format() const;
    void attach(const SurfaceHandle& handle);
    void resize(uint32_t width, uint32_t height);
    bool acquire();
    void present();
    void releaseFrame();
    WGPUTextureView view() const noexcept;
    Device& device() const noexcept { return Tracked::device(); }

private:
    void releaseSurface();

    struct State;
    std::unique_ptr<State> state_;
};

} // namespace Wgpu
