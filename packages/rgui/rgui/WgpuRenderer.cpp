#include "WgpuRenderer.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <span>

#include <RmlUi/Core/Context.h>
#include <glm/gtc/type_ptr.hpp>
#include <lattice-tools/Exception.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/Native.hpp>
#include <wgpu/ShaderFile.hpp>

namespace Rgui {
namespace {

constexpr uint32_t UniformAlignment = 256;

struct alignas(16) DrawUniform {
    glm::mat4 transform{1.0f};
    glm::vec2 translation{0.0f, 0.0f};
    glm::vec2 pad{0.0f, 0.0f};
};
static_assert(sizeof(DrawUniform) == 80);
static_assert(sizeof(Rml::Vertex) == 20);
static_assert(offsetof(Rml::Vertex, position) == 0);
static_assert(offsetof(Rml::Vertex, colour) == 8);
static_assert(offsetof(Rml::Vertex, tex_coord) == 12);

glm::mat4 orthoProjection(uint32_t width, uint32_t height) {
    glm::mat4 m(1.0f);
    m[0][0] = 2.0f / static_cast<float>(width);
    m[1][1] = -2.0f / static_cast<float>(height);
    m[2][2] = 0.0f;
    m[3][0] = -1.0f;
    m[3][1] = 1.0f;
    m[3][2] = 0.0f;
    return m;
}

} // namespace

WgpuRenderer::WgpuRenderer(Wgpu::Device& device, std::filesystem::path shaderPath) : device_(device) {
    const auto path = shaderPath.empty() ? std::filesystem::path(RGUI_SHADERS) / "Ui.wgsl" : std::move(shaderPath);
    const std::string source = Wgpu::readShader(path);
    Wgpu::requireShaderConstant(source, "VERTEX_STRIDE", static_cast<int64_t>(sizeof(Rml::Vertex)), "Ui");
    shader_ = std::make_unique<Wgpu::Shader>(device_, Wgpu::ShaderDesc{.source = source, .label = "rgui/ui"});

    // Group 0: dynamic uniform buffer (per-draw transform + translation).
    WGPUBindGroupLayoutEntry uEntry{};
    uEntry.binding = 0;
    uEntry.visibility = WGPUShaderStage_Vertex;
    uEntry.buffer.type = WGPUBufferBindingType_Uniform;
    uEntry.buffer.hasDynamicOffset = true;
    uEntry.buffer.minBindingSize = sizeof(DrawUniform);
    WGPUBindGroupLayoutDescriptor uLayoutDesc{};
    uLayoutDesc.label = Wgpu::nativeString("rgui/uniform-layout");
    uLayoutDesc.entryCount = 1;
    uLayoutDesc.entries = &uEntry;
    uniformLayout_ = wgpuDeviceCreateBindGroupLayout(device_.native(), &uLayoutDesc);

    // Group 1: UI texture + linear sampler.
    WGPUBindGroupLayoutEntry tEntries[2]{};
    tEntries[0].binding = 0;
    tEntries[0].visibility = WGPUShaderStage_Fragment;
    tEntries[0].texture.sampleType = WGPUTextureSampleType_Float;
    tEntries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    tEntries[1].binding = 1;
    tEntries[1].visibility = WGPUShaderStage_Fragment;
    tEntries[1].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor tLayoutDesc{};
    tLayoutDesc.label = Wgpu::nativeString("rgui/texture-layout");
    tLayoutDesc.entryCount = 2;
    tLayoutDesc.entries = tEntries;
    textureLayout_ = wgpuDeviceCreateBindGroupLayout(device_.native(), &tLayoutDesc);

    WGPUBindGroupLayout layouts[2]{uniformLayout_, textureLayout_};
    WGPUPipelineLayoutDescriptor pLayoutDesc{};
    pLayoutDesc.label = Wgpu::nativeString("rgui/pipeline-layout");
    pLayoutDesc.bindGroupLayoutCount = 2;
    pLayoutDesc.bindGroupLayouts = layouts;
    pipelineLayout_ = wgpuDeviceCreatePipelineLayout(device_.native(), &pLayoutDesc);

    WGPUSamplerDescriptor sampDesc{};
    sampDesc.label = Wgpu::nativeString("rgui/sampler");
    sampDesc.addressModeU = WGPUAddressMode_ClampToEdge;
    sampDesc.addressModeV = WGPUAddressMode_ClampToEdge;
    sampDesc.addressModeW = WGPUAddressMode_ClampToEdge;
    sampDesc.magFilter = WGPUFilterMode_Linear;
    sampDesc.minFilter = WGPUFilterMode_Linear;
    sampDesc.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    sampDesc.maxAnisotropy = 1;
    sampler_ = wgpuDeviceCreateSampler(device_.native(), &sampDesc);

    // 1x1 white fallback texture for untextured geometry (rects, borders).
    static constexpr uint8_t whitePixel[4]{255, 255, 255, 255};
    whiteTexture_ = std::make_unique<TextureEntry>();
    whiteTexture_->texture = std::make_unique<Wgpu::Texture>(
        device_, Wgpu::TextureDesc{.width = 1,
                                   .height = 1,
                                   .format = Wgpu::TextureFormat::RGBA8Unorm,
                                   .usage = Wgpu::TextureUsage::TextureBinding | Wgpu::TextureUsage::CopyDestination,
                                   .label = "rgui/white"});
    WGPUTexelCopyTextureInfo dst{.texture = whiteTexture_->texture->native(),
                                 .mipLevel = 0,
                                 .origin = {0, 0, 0},
                                 .aspect = WGPUTextureAspect_All};
    WGPUTexelCopyBufferLayout layout{.offset = 0, .bytesPerRow = 4, .rowsPerImage = 1};
    WGPUExtent3D extent{1, 1, 1};
    wgpuQueueWriteTexture(device_.queue(), &dst, whitePixel, sizeof(whitePixel), &layout, &extent);
    whiteTexture_->bindGroup = createTextureBindGroup(whiteTexture_->texture->view());

    ensureUniformCapacity(64);
}

WgpuRenderer::~WgpuRenderer() {
    geometries_.clear();
    textures_.clear();
    retiredGeometries_.clear();
    retiredTextures_.clear();
    whiteTexture_.reset();
    if (uniformBindGroup_) wgpuBindGroupRelease(uniformBindGroup_);
    uniformBuffer_.reset();
    if (sampler_) wgpuSamplerRelease(sampler_);
    for (auto& [_, pipeline] : pipelines_)
        if (pipeline) wgpuRenderPipelineRelease(pipeline);
    pipelines_.clear();
    if (pipelineLayout_) wgpuPipelineLayoutRelease(pipelineLayout_);
    if (textureLayout_) wgpuBindGroupLayoutRelease(textureLayout_);
    if (uniformLayout_) wgpuBindGroupLayoutRelease(uniformLayout_);
}

WGPURenderPipeline WgpuRenderer::pipelineFor(Wgpu::TextureFormat colorFormat) {
    for (const auto& [fmt, pipeline] : pipelines_)
        if (fmt == colorFormat) return pipeline;

    WGPUVertexAttribute attrs[3]{};
    attrs[0] = {.format = WGPUVertexFormat_Float32x2, .offset = offsetof(Rml::Vertex, position), .shaderLocation = 0};
    attrs[1] = {.format = WGPUVertexFormat_Uint32, .offset = offsetof(Rml::Vertex, colour), .shaderLocation = 1};
    attrs[2] = {.format = WGPUVertexFormat_Float32x2, .offset = offsetof(Rml::Vertex, tex_coord), .shaderLocation = 2};
    WGPUVertexBufferLayout vLayout{};
    vLayout.arrayStride = sizeof(Rml::Vertex);
    vLayout.stepMode = WGPUVertexStepMode_Vertex;
    vLayout.attributeCount = 3;
    vLayout.attributes = attrs;

    // RmlUi 6.x uses premultiplied RGBA8 for both textures and vertex colors.
    WGPUBlendState blend{};
    blend.color = {.operation = WGPUBlendOperation_Add,
                   .srcFactor = WGPUBlendFactor_One,
                   .dstFactor = WGPUBlendFactor_OneMinusSrcAlpha};
    blend.alpha = {.operation = WGPUBlendOperation_Add,
                   .srcFactor = WGPUBlendFactor_One,
                   .dstFactor = WGPUBlendFactor_OneMinusSrcAlpha};

    WGPUColorTargetState colorTarget{};
    colorTarget.format = Wgpu::nativeFormat(colorFormat);
    colorTarget.writeMask = WGPUColorWriteMask_All;
    colorTarget.blend = &blend;

    WGPUFragmentState fragment{};
    fragment.module = shader_->native();
    fragment.entryPoint = Wgpu::nativeString("fs");
    fragment.targetCount = 1;
    fragment.targets = &colorTarget;

    WGPURenderPipelineDescriptor pipeDesc{};
    pipeDesc.label = Wgpu::nativeString("rgui/ui-pipeline");
    pipeDesc.layout = pipelineLayout_;
    pipeDesc.vertex.module = shader_->native();
    pipeDesc.vertex.entryPoint = Wgpu::nativeString("vs");
    pipeDesc.vertex.bufferCount = 1;
    pipeDesc.vertex.buffers = &vLayout;
    pipeDesc.fragment = &fragment;
    pipeDesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pipeDesc.primitive.frontFace = WGPUFrontFace_CCW;
    pipeDesc.primitive.cullMode = WGPUCullMode_None;
    pipeDesc.multisample.count = 1;
    pipeDesc.multisample.mask = 0xFFFFFFFF;

    WGPURenderPipeline pipeline = wgpuDeviceCreateRenderPipeline(device_.native(), &pipeDesc);
    if (!pipeline) throw Lattice::Exception<WgpuRenderer>("failed to create Rgui render pipeline");
    pipelines_.emplace_back(colorFormat, pipeline);
    return pipeline;
}

WGPUBindGroup WgpuRenderer::createTextureBindGroup(WGPUTextureView view) {
    WGPUBindGroupEntry entries[2]{};
    entries[0].binding = 0;
    entries[0].textureView = view;
    entries[1].binding = 1;
    entries[1].sampler = sampler_;
    WGPUBindGroupDescriptor desc{};
    desc.label = Wgpu::nativeString("rgui/texture-group");
    desc.layout = textureLayout_;
    desc.entryCount = 2;
    desc.entries = entries;
    return wgpuDeviceCreateBindGroup(device_.native(), &desc);
}

void WgpuRenderer::ensureUniformCapacity(size_t drawCount) {
    if (drawCount <= uniformCapacity_) return;
    size_t next = std::max<size_t>(64, uniformCapacity_ * 2);
    while (next < drawCount) next *= 2;
    if (uniformBindGroup_) {
        wgpuBindGroupRelease(uniformBindGroup_);
        uniformBindGroup_ = nullptr;
    }
    uniformBuffer_ = std::make_unique<Wgpu::Buffer>(
        device_, Wgpu::BufferDesc{.size = next * UniformAlignment,
                                  .usage = Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination,
                                  .label = "rgui/uniforms"});
    WGPUBindGroupEntry entry{};
    entry.binding = 0;
    entry.buffer = uniformBuffer_->native();
    entry.offset = 0;
    entry.size = sizeof(DrawUniform);
    WGPUBindGroupDescriptor desc{};
    desc.label = Wgpu::nativeString("rgui/uniform-group");
    desc.layout = uniformLayout_;
    desc.entryCount = 1;
    desc.entries = &entry;
    uniformBindGroup_ = wgpuDeviceCreateBindGroup(device_.native(), &desc);
    uniformCapacity_ = next;
}

void WgpuRenderer::flushRetired() {
    retiredGeometries_.clear();
    retiredTextures_.clear();
}

Rml::CompiledGeometryHandle WgpuRenderer::CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                          Rml::Span<const int> indices) {
    if (vertices.empty() || indices.empty()) return 0;
    auto geom = std::make_unique<Geometry>();
    const uint64_t vBytes = vertices.size() * sizeof(Rml::Vertex);
    const uint64_t iBytes = indices.size() * sizeof(int);
    geom->vertices = std::make_unique<Wgpu::Buffer>(
        device_, Wgpu::BufferDesc{.size = (vBytes + 3) & ~uint64_t(3),
                                  .usage = Wgpu::BufferUsage::Vertex | Wgpu::BufferUsage::CopyDestination,
                                  .label = "rgui/vb"});
    geom->indices = std::make_unique<Wgpu::Buffer>(
        device_, Wgpu::BufferDesc{.size = (iBytes + 3) & ~uint64_t(3),
                                  .usage = Wgpu::BufferUsage::Index | Wgpu::BufferUsage::CopyDestination,
                                  .label = "rgui/ib"});
    geom->indexCount = static_cast<uint32_t>(indices.size());
    device_.writeBuffer(*geom->vertices, 0, std::as_bytes(std::span(vertices.data(), vertices.size())));
    device_.writeBuffer(*geom->indices, 0, std::as_bytes(std::span(indices.data(), indices.size())));
    const auto handle = static_cast<Rml::CompiledGeometryHandle>(nextGeometry_++);
    geometries_.emplace(handle, std::move(geom));
    return handle;
}

void WgpuRenderer::RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                                  Rml::TextureHandle texture) {
    if (!geometry) return;
    frameDraws_.push_back(DrawCommand{
        .geometry = geometry,
        .texture = texture,
        .translation = translation,
        .transform = hasTransform_ ? currentTransform_ : glm::mat4(1.0f),
        .scissor = scissorEnabled_,
        .scissorRect = scissorRect_,
    });
}

void WgpuRenderer::ReleaseGeometry(Rml::CompiledGeometryHandle geometry) {
    if (const auto it = geometries_.find(geometry); it != geometries_.end()) {
        retiredGeometries_.push_back(std::move(it->second));
        geometries_.erase(it);
    }
}

Rml::TextureHandle WgpuRenderer::LoadTexture(Rml::Vector2i&, const Rml::String&) { return 0; }

Rml::TextureHandle WgpuRenderer::GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i sourceDimensions) {
    if (source.empty() || sourceDimensions.x <= 0 || sourceDimensions.y <= 0) return 0;
    const auto width = static_cast<uint32_t>(sourceDimensions.x);
    const auto height = static_cast<uint32_t>(sourceDimensions.y);
    auto entry = std::make_unique<TextureEntry>();
    entry->texture = std::make_unique<Wgpu::Texture>(
        device_, Wgpu::TextureDesc{.width = width,
                                   .height = height,
                                   .format = Wgpu::TextureFormat::RGBA8Unorm,
                                   .usage = Wgpu::TextureUsage::TextureBinding | Wgpu::TextureUsage::CopyDestination,
                                   .label = "rgui/tex"});
    WGPUTexelCopyTextureInfo dst{
        .texture = entry->texture->native(), .mipLevel = 0, .origin = {0, 0, 0}, .aspect = WGPUTextureAspect_All};
    WGPUTexelCopyBufferLayout layout{.offset = 0, .bytesPerRow = width * 4, .rowsPerImage = height};
    WGPUExtent3D extent{width, height, 1};
    wgpuQueueWriteTexture(device_.queue(), &dst, source.data(), source.size(), &layout, &extent);
    entry->bindGroup = createTextureBindGroup(entry->texture->view());
    const auto handle = static_cast<Rml::TextureHandle>(nextTexture_++);
    textures_.emplace(handle, std::move(entry));
    return handle;
}

void WgpuRenderer::ReleaseTexture(Rml::TextureHandle texture) {
    if (const auto it = textures_.find(texture); it != textures_.end()) {
        retiredTextures_.push_back(std::move(it->second));
        textures_.erase(it);
    }
}

void WgpuRenderer::EnableScissorRegion(bool enable) { scissorEnabled_ = enable; }

void WgpuRenderer::SetScissorRegion(Rml::Rectanglei region) { scissorRect_ = region; }

void WgpuRenderer::SetTransform(const Rml::Matrix4f* transform) {
    hasTransform_ = (transform != nullptr);
    if (transform) std::memcpy(glm::value_ptr(currentTransform_), transform->data(), sizeof(glm::mat4));
}

void WgpuRenderer::renderFrame(WGPUTextureView target, Wgpu::TextureFormat colorFormat, uint32_t width, uint32_t height,
                               Rml::Context& context, std::array<float, 4> clearColor) {
    if (!target || !width || !height) return;
    WGPURenderPipeline pipeline = pipelineFor(colorFormat);
    frameDraws_.clear();
    scissorEnabled_ = false;
    hasTransform_ = false;

    context.Render();

    const glm::mat4 projection = orthoProjection(width, height);
    if (!frameDraws_.empty()) {
        ensureUniformCapacity(frameDraws_.size());
        std::vector<std::byte> staged(frameDraws_.size() * UniformAlignment);
        for (size_t i = 0; i < frameDraws_.size(); ++i) {
            const auto& cmd = frameDraws_[i];
            const DrawUniform u{.transform = projection * cmd.transform,
                                .translation = {cmd.translation.x, cmd.translation.y}};
            std::memcpy(staged.data() + i * UniformAlignment, &u, sizeof(u));
        }
        device_.writeBuffer(*uniformBuffer_, 0, staged);
    }

    Wgpu::CommandList commands{device_};
    WGPURenderPassColorAttachment color{};
    color.view = target;
    color.loadOp = WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    color.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
    color.clearValue = {clearColor[0], clearColor[1], clearColor[2], clearColor[3]};
    WGPURenderPassDescriptor passDesc{};
    passDesc.colorAttachmentCount = 1;
    passDesc.colorAttachments = &color;

    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(commands.encoder(), &passDesc);
    if (!pass) throw Lattice::Exception<WgpuRenderer>("failed to begin Rgui render pass");
    commands.passBegan();

    wgpuRenderPassEncoderSetViewport(pass, 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f,
                                     1.0f);
    wgpuRenderPassEncoderSetPipeline(pass, pipeline);

    for (size_t i = 0; i < frameDraws_.size(); ++i) {
        const auto& cmd = frameDraws_[i];
        const auto geomIt = geometries_.find(cmd.geometry);
        if (geomIt == geometries_.end()) continue;

        uint32_t sx = 0, sy = 0, sw = width, sh = height;
        if (cmd.scissor) {
            const int x0 = std::clamp(cmd.scissorRect.Left(), 0, static_cast<int>(width));
            const int y0 = std::clamp(cmd.scissorRect.Top(), 0, static_cast<int>(height));
            const int x1 = std::clamp(cmd.scissorRect.Right(), x0, static_cast<int>(width));
            const int y1 = std::clamp(cmd.scissorRect.Bottom(), y0, static_cast<int>(height));
            sx = static_cast<uint32_t>(x0);
            sy = static_cast<uint32_t>(y0);
            sw = static_cast<uint32_t>(x1 - x0);
            sh = static_cast<uint32_t>(y1 - y0);
            if (!sw || !sh) continue;
        }
        wgpuRenderPassEncoderSetScissorRect(pass, sx, sy, sw, sh);

        const uint32_t dynOffset = static_cast<uint32_t>(i * UniformAlignment);
        wgpuRenderPassEncoderSetBindGroup(pass, 0, uniformBindGroup_, 1, &dynOffset);

        WGPUBindGroup texGroup = whiteTexture_->bindGroup;
        if (cmd.texture) {
            if (const auto texIt = textures_.find(cmd.texture); texIt != textures_.end())
                texGroup = texIt->second->bindGroup;
        }
        wgpuRenderPassEncoderSetBindGroup(pass, 1, texGroup, 0, nullptr);

        wgpuRenderPassEncoderSetVertexBuffer(pass, 0, geomIt->second->vertices->native(), 0, WGPU_WHOLE_SIZE);
        wgpuRenderPassEncoderSetIndexBuffer(pass, geomIt->second->indices->native(), WGPUIndexFormat_Uint32, 0,
                                            WGPU_WHOLE_SIZE);
        wgpuRenderPassEncoderDrawIndexed(pass, geomIt->second->indexCount, 1, 0, 0, 0);
    }

    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    commands.passEnded();
    commands.submit();
    flushRetired();
}

} // namespace Rgui
