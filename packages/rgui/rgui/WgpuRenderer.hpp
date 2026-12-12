#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include <RmlUi/Core/RenderInterface.h>
#include <glm/mat4x4.hpp>
#include <webgpu/webgpu.h>
#include <wgpu/Device.hpp>
#include <wgpu/Resources.hpp>
#include <wgpu/Types.hpp>

namespace Rml {
class Context;
}

namespace Rgui {

/// WebGPU implementation of Rml::RenderInterface using premultiplied alpha and a deferred per-frame draw list.
class WgpuRenderer final : public Rml::RenderInterface {
public:
    explicit WgpuRenderer(Wgpu::Device& device, std::filesystem::path shaderPath = {});
    ~WgpuRenderer() override;

    WgpuRenderer(const WgpuRenderer&) = delete;
    WgpuRenderer& operator=(const WgpuRenderer&) = delete;

    void renderFrame(WGPUTextureView target, Wgpu::TextureFormat colorFormat, uint32_t width, uint32_t height,
                     Rml::Context& context, std::array<float, 4> clearColor = {0.102f, 0.106f, 0.118f, 1.0f});

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                Rml::Span<const int> indices) override;
    void RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                        Rml::TextureHandle texture) override;
    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override;

    Rml::TextureHandle LoadTexture(Rml::Vector2i& textureDimensions, const Rml::String& source) override;
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i sourceDimensions) override;
    void ReleaseTexture(Rml::TextureHandle texture) override;

    void EnableScissorRegion(bool enable) override;
    void SetScissorRegion(Rml::Rectanglei region) override;
    void SetTransform(const Rml::Matrix4f* transform) override;

private:
    struct Geometry {
        std::unique_ptr<Wgpu::Buffer> vertices;
        std::unique_ptr<Wgpu::Buffer> indices;
        uint32_t indexCount = 0;
    };

    struct TextureEntry {
        std::unique_ptr<Wgpu::Texture> texture;
        WGPUBindGroup bindGroup = nullptr;
        ~TextureEntry() {
            if (bindGroup) wgpuBindGroupRelease(bindGroup);
        }
    };

    struct DrawCommand {
        Rml::CompiledGeometryHandle geometry = 0;
        Rml::TextureHandle texture = 0;
        Rml::Vector2f translation{0.0f, 0.0f};
        glm::mat4 transform{1.0f};
        bool scissor = false;
        Rml::Rectanglei scissorRect{};
    };

    void ensureUniformCapacity(size_t drawCount);
    void flushRetired();
    WGPUBindGroup createTextureBindGroup(WGPUTextureView view);
    WGPURenderPipeline pipelineFor(Wgpu::TextureFormat colorFormat);

    Wgpu::Device& device_;
    std::unique_ptr<Wgpu::Shader> shader_;
    WGPUBindGroupLayout uniformLayout_ = nullptr;
    WGPUBindGroupLayout textureLayout_ = nullptr;
    WGPUPipelineLayout pipelineLayout_ = nullptr;
    std::vector<std::pair<Wgpu::TextureFormat, WGPURenderPipeline>> pipelines_;
    WGPUSampler sampler_ = nullptr;

    std::unique_ptr<Wgpu::Buffer> uniformBuffer_;
    WGPUBindGroup uniformBindGroup_ = nullptr;
    size_t uniformCapacity_ = 0;

    std::unique_ptr<TextureEntry> whiteTexture_;
    uintptr_t nextGeometry_ = 1;
    uintptr_t nextTexture_ = 1;
    std::unordered_map<Rml::CompiledGeometryHandle, std::unique_ptr<Geometry>> geometries_;
    std::unordered_map<Rml::TextureHandle, std::unique_ptr<TextureEntry>> textures_;
    std::vector<std::unique_ptr<Geometry>> retiredGeometries_;
    std::vector<std::unique_ptr<TextureEntry>> retiredTextures_;

    bool scissorEnabled_ = false;
    Rml::Rectanglei scissorRect_{};
    bool hasTransform_ = false;
    glm::mat4 currentTransform_{1.0f};
    std::vector<DrawCommand> frameDraws_;
};

} // namespace Rgui
