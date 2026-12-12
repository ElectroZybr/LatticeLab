#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <RmlUi/Core/RenderInterface.h>
#include <rgui/ExternalTextureAPI.hpp>
#include <webgpu/webgpu.h>
#include <wgpu/Device.hpp>
#include <wgpu/Types.hpp>

namespace Rml {
class Context;
}

namespace Rgui {

struct CaptureRect { int x = 0, y = 0, width = 0, height = 0; };

/// WebGPU Rml::RenderInterface: SVG/raster LoadTexture, stencil clip mask, layers/filters/gradients,
/// ExternalTextureAPI, and headless offscreen screenshot capture.
class WgpuRenderer final : public Rml::RenderInterface {
public:
    using IconResolver = std::function<std::optional<std::string>(std::string_view)>;

    explicit WgpuRenderer(Wgpu::Device& device, std::filesystem::path shaderPath = {});
    ~WgpuRenderer() override;
    WgpuRenderer(const WgpuRenderer&) = delete;
    WgpuRenderer& operator=(const WgpuRenderer&) = delete;

    void setDpiScale(float scale) noexcept;
    void setIconResolver(IconResolver resolver);

    Rml::TextureHandle registerExternalTexture(WGPUTextureView view, uint32_t width, uint32_t height,
                                               AlphaMode alpha = AlphaMode::Opaque);
    void updateExternalTexture(Rml::TextureHandle handle, WGPUTextureView view, uint32_t width, uint32_t height);
    void unregisterExternalTexture(Rml::TextureHandle handle);

    void renderFrame(WGPUTextureView target, Wgpu::TextureFormat colorFormat, uint32_t width, uint32_t height,
                     Rml::Context& context, std::array<float, 4> clearColor = {0.102f, 0.106f, 0.118f, 1.0f});
    void captureToFile(Rml::Context& context, const std::filesystem::path& path, CaptureRect rect = {},
                       std::array<float, 4> clearColor = {0.102f, 0.106f, 0.118f, 1.0f});

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> v, Rml::Span<const int> i) override;
    void RenderGeometry(Rml::CompiledGeometryHandle g, Rml::Vector2f tr, Rml::TextureHandle tex) override;
    void ReleaseGeometry(Rml::CompiledGeometryHandle g) override;
    Rml::TextureHandle LoadTexture(Rml::Vector2i& dims, const Rml::String& source) override;
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> src, Rml::Vector2i dims) override;
    void ReleaseTexture(Rml::TextureHandle texture) override;
    void EnableScissorRegion(bool enable) override;
    void SetScissorRegion(Rml::Rectanglei region) override;
    void EnableClipMask(bool enable) override;
    void RenderToClipMask(Rml::ClipMaskOperation op, Rml::CompiledGeometryHandle g, Rml::Vector2f tr) override;
    void SetTransform(const Rml::Matrix4f* transform) override;
    Rml::LayerHandle PushLayer() override;
    void CompositeLayers(Rml::LayerHandle src, Rml::LayerHandle dst, Rml::BlendMode blend,
                         Rml::Span<const Rml::CompiledFilterHandle> filters) override;
    void PopLayer() override;
    Rml::TextureHandle SaveLayerAsTexture() override;
    Rml::CompiledFilterHandle SaveLayerAsMaskImage() override;
    Rml::CompiledFilterHandle CompileFilter(const Rml::String& name, const Rml::Dictionary& params) override;
    void ReleaseFilter(Rml::CompiledFilterHandle filter) override;
    Rml::CompiledShaderHandle CompileShader(const Rml::String& name, const Rml::Dictionary& params) override;
    void RenderShader(Rml::CompiledShaderHandle sh, Rml::CompiledGeometryHandle g, Rml::Vector2f tr,
                      Rml::TextureHandle tex) override;
    void ReleaseShader(Rml::CompiledShaderHandle shader) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace Rgui
