#pragma once

#include <cstdint>
#include <memory>

#include <glm/vec2.hpp>
#include <webgpu/webgpu.h>
#include <window-manager/WindowAPI.hpp>
#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>
#include <wgpu/Surface.hpp>

/// Where Render draws a frame: the surface of a window or a texture of its own.
class FrameTarget {
public:
    virtual ~FrameTarget() = default;

    virtual Wgpu::TextureFormat format() const = 0;
    /// Size of the next frame in pixels; zero: nothing to draw.
    virtual glm::uvec2 size() = 0;
    /// Color view of the next frame; null: no frame now.
    virtual WGPUTextureView acquire() = 0;
    virtual void present() = 0;
    /// Drop an acquired frame without presenting it.
    virtual void release() = 0;
};

/// The surface of a native window.
class SurfaceTarget final : public FrameTarget {
public:
    SurfaceTarget(Wgpu::Device& device, WindowAPI& window);

    Wgpu::TextureFormat format() const override { return surface_.format(); }
    glm::uvec2 size() override;
    WGPUTextureView acquire() override;
    void present() override { surface_.present(); }
    void release() override { surface_.releaseFrame(); }

private:
    WindowAPI& window_;
    Wgpu::Surface surface_;
};

/// A texture of the size it is given: what a frame consumer reads (CopySource, TextureBinding).
class TextureTarget final : public FrameTarget {
public:
    TextureTarget(Wgpu::Device& device, Wgpu::TextureFormat format);

    void resize(glm::uvec2 size) noexcept { size_ = size; }
    /// The texture frames are drawn into; null before the first one.
    Wgpu::Texture* texture() const noexcept { return texture_.get(); }
    /// Number of the last presented frame; 0 before the first one.
    uint64_t frame() const noexcept { return frame_; }

    Wgpu::TextureFormat format() const override { return format_; }
    glm::uvec2 size() override { return size_; }
    WGPUTextureView acquire() override;
    void present() override { ++frame_; }
    void release() override {}

private:
    Wgpu::Device& device_;
    Wgpu::TextureFormat format_;
    glm::uvec2 size_{};
    std::unique_ptr<Wgpu::Texture> texture_;
    uint64_t frame_ = 0;
};
