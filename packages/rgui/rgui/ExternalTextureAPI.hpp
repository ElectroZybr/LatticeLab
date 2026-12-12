#pragma once

#include <cstdint>

#include <RmlUi/Core/Types.h>
#include <webgpu/webgpu.h>

namespace Rgui {

enum class AlphaMode : uint8_t { Premultiplied, Straight, Opaque };

/// Zero-copy registration of external WebGPU texture views (3D viewports, GPU plots) inside WgpuRenderer.
class ExternalTextureAPI {
public:
    virtual ~ExternalTextureAPI() = default;
    virtual Rml::TextureHandle registerTexture(WGPUTextureView view, uint32_t width, uint32_t height,
                                               AlphaMode alpha = AlphaMode::Opaque) = 0;
    virtual void updateTexture(Rml::TextureHandle handle, WGPUTextureView view, uint32_t width, uint32_t height) = 0;
    virtual void unregisterTexture(Rml::TextureHandle handle) = 0;
};

} // namespace Rgui
