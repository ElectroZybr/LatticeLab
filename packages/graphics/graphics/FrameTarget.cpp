#include "FrameTarget.hpp"

namespace {

Wgpu::SurfaceHandle toSurfaceHandle(const NativeWindow& native) {
    using Src = NativeWindow::Kind;
    using Dst = Wgpu::SurfaceHandle::Kind;
    Dst kind = Dst::None;
    switch (native.kind) {
    case Src::Win32: kind = Dst::Win32; break;
    case Src::X11: kind = Dst::X11; break;
    case Src::Wayland: kind = Dst::Wayland; break;
    case Src::Cocoa: kind = Dst::Cocoa; break;
    case Src::Metal: kind = Dst::Metal; break;
    default: break;
    }
    return {
        .kind = kind, .display = native.display, .window = native.window, .extra = native.extra, .owner = native.owner};
}

} // namespace

SurfaceTarget::SurfaceTarget(Wgpu::Device& device, WindowAPI& window)
    : window_(window), surface_(device, toSurfaceHandle(window.native())) {}

glm::uvec2 SurfaceTarget::size() {
    if (window_.shouldClose()) return {};
    const auto size = window_.framebufferSize();
    const glm::uvec2 framebuffer{size.x > 0 ? uint32_t(size.x) : 0u, size.y > 0 ? uint32_t(size.y) : 0u};
    surface_.resize(framebuffer.x, framebuffer.y);
    return framebuffer;
}

WGPUTextureView SurfaceTarget::acquire() { return surface_.acquire() ? surface_.view() : nullptr; }

TextureTarget::TextureTarget(Wgpu::Device& device, Wgpu::TextureFormat format) : device_(device), format_(format) {}

WGPUTextureView TextureTarget::acquire() {
    if (!size_.x || !size_.y) return nullptr;
    if (!texture_ || texture_->width() != size_.x || texture_->height() != size_.y)
        texture_ = std::make_unique<Wgpu::Texture>(
            device_, Wgpu::TextureDesc{.width = size_.x,
                                       .height = size_.y,
                                       .format = format_,
                                       .usage = Wgpu::TextureUsage::RenderAttachment | Wgpu::TextureUsage::CopySource |
                                                Wgpu::TextureUsage::TextureBinding,
                                       .label = "render/target"});
    return texture_->view();
}
