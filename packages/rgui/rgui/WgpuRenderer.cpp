#include "WgpuRenderer.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/DecorationTypes.h>
#include <RmlUi/Core/Dictionary.h>
#include <glm/gtc/type_ptr.hpp>
#include <glm/mat4x4.hpp>
#include <lattice-tools/Exception.hpp>
#include <lunasvg/lunasvg.h>
#include <wgpu/CommandList.hpp>
#include <wgpu/Native.hpp>
#include <wgpu/Resources.hpp>
#include <wgpu/ShaderFile.hpp>

#include "RmlRuntime.hpp"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-function"
#if !defined(__clang__)
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif
#endif
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image.h>
#include <stb_image_write.h>
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace Rgui {
namespace {

constexpr uint32_t UniformAlign = 256, GradAlign = 512, MsaaSamples = 4;
enum class StencilMode : uint8_t { Disabled, TestEqual, WriteReplace, IntersectIncr };
enum class CmdKind : uint8_t { Draw, StencilClear, StencilDraw, Composite, SaveTex, SaveMask, DrawShader };
enum class FilterKind : uint8_t { Opacity, Blur, DropShadow, ColorMatrix, Mask, Passthrough };
enum class GradKind : uint8_t { Linear, Radial, Conic };

struct alignas(16) DrawUniform {
    glm::mat4 transform{1.0f};
    glm::vec2 translation{0}, pad{0};
};
struct alignas(16) FilterUniform {
    glm::vec4 uvRect{0, 0, 1, 1}, param0{1, 0, 0, 0}, color{0};
    glm::mat4 matrix{1.0f};
    glm::vec4 bias{0};
};
struct alignas(16) GradientUniform {
    glm::mat4 transform{1.0f};
    glm::vec2 translation{0}, p0{0}, p1{0}, pad0{0};
    glm::vec4 params{0};
    std::array<glm::vec4, 16> colors{};
    std::array<glm::vec4, 4> positions{};
};
static_assert(sizeof(DrawUniform) == 80 && sizeof(FilterUniform) == 128 && sizeof(GradientUniform) == 432 &&
              sizeof(Rml::Vertex) == 20);

struct BindGroupRef {
    WGPUBindGroup ptr = nullptr;
    BindGroupRef() = default;
    ~BindGroupRef() { reset(); }
    BindGroupRef(const BindGroupRef&) = delete;
    BindGroupRef& operator=(const BindGroupRef&) = delete;
    BindGroupRef(BindGroupRef&& o) noexcept : ptr(std::exchange(o.ptr, nullptr)) {}
    BindGroupRef& operator=(BindGroupRef&& o) noexcept {
        if (this != &o) {
            reset();
            ptr = std::exchange(o.ptr, nullptr);
        }
        return *this;
    }
    void reset(WGPUBindGroup next = nullptr) noexcept {
        if (ptr) wgpuBindGroupRelease(ptr);
        ptr = next;
    }
    WGPUBindGroup release() noexcept { return std::exchange(ptr, nullptr); }
    operator WGPUBindGroup() const noexcept { return ptr; }
};
struct Geometry {
    std::unique_ptr<Wgpu::Buffer> vertices, indices;
    uint32_t indexCount = 0;
};
struct TextureEntry {
    std::unique_ptr<Wgpu::Texture> texture;
    BindGroupRef bindGroup;
    uint32_t width = 0, height = 0;
    AlphaMode alpha = AlphaMode::Premultiplied;
    bool external = false;
};
struct MsaaTex {
    WGPUTexture tex = nullptr;
    WGPUTextureView view = nullptr;
    uint32_t width = 0, height = 0;
    Wgpu::TextureFormat fmt = Wgpu::TextureFormat::Undefined;
    MsaaTex() = default;
    ~MsaaTex() { reset(); }
    MsaaTex(const MsaaTex&) = delete;
    MsaaTex& operator=(const MsaaTex&) = delete;
    MsaaTex(MsaaTex&& o) noexcept
        : tex(std::exchange(o.tex, nullptr)), view(std::exchange(o.view, nullptr)), width(std::exchange(o.width, 0u)),
          height(std::exchange(o.height, 0u)), fmt(o.fmt) {}
    MsaaTex& operator=(MsaaTex&& o) noexcept {
        if (this != &o) {
            reset();
            tex = std::exchange(o.tex, nullptr), view = std::exchange(o.view, nullptr);
            width = std::exchange(o.width, 0u), height = std::exchange(o.height, 0u), fmt = o.fmt;
        }
        return *this;
    }
    void reset() noexcept {
        if (view) wgpuTextureViewRelease(std::exchange(view, nullptr));
        if (tex) wgpuTextureRelease(std::exchange(tex, nullptr));
        width = height = 0;
    }
    void ensure(Wgpu::Device& dev, uint32_t w, uint32_t h, Wgpu::TextureFormat f, const char* lbl) {
        if (tex && view && width == w && height == h && fmt == f) return;
        reset();
        WGPUTextureDescriptor td{};
        td.label = Wgpu::nativeString(lbl);
        td.size = {w, h, 1};
        td.mipLevelCount = 1;
        td.sampleCount = MsaaSamples;
        td.dimension = WGPUTextureDimension_2D;
        td.format = Wgpu::nativeFormat(f);
        td.usage = WGPUTextureUsage_RenderAttachment;
        tex = wgpuDeviceCreateTexture(dev.native(), &td);
        if (!tex) throw Lattice::Exception<WgpuRenderer>("failed to create MSAA texture '{}'", lbl);
        view = wgpuTextureCreateView(tex, nullptr);
        if (!view) {
            wgpuTextureRelease(std::exchange(tex, nullptr));
            throw Lattice::Exception<WgpuRenderer>("failed to create MSAA view '{}'", lbl);
        }
        width = w, height = h, fmt = f;
    }
};
struct LayerSlot {
    std::unique_ptr<Wgpu::Texture> color;
    MsaaTex msaaColor, msaaDepthStencil;
    BindGroupRef bindGroup;
};
struct FilterEntry {
    FilterKind kind = FilterKind::Passthrough;
    float param = 1.0f;
    glm::vec2 offset{0};
    glm::vec4 color{0}, bias{0};
    glm::mat4 matrix{1.0f};
    std::unique_ptr<Wgpu::Texture> maskTex;
    BindGroupRef maskGroup;
};
struct ShaderEntry {
    GradKind kind = GradKind::Linear;
    GradientUniform base{};
};
struct RenderCmd {
    CmdKind kind = CmdKind::Draw;
    uintptr_t handle = 0;
    Rml::TextureHandle texture = 0;
    Rml::LayerHandle srcLayer = 0, dstLayer = 0;
    Rml::BlendMode blend = Rml::BlendMode::Blend;
    StencilMode stencil = StencilMode::Disabled;
    uint8_t stencilRef = 0;
    Rml::Vector2f translation{0};
    glm::mat4 transform{1.0f};
    bool scissor = false;
    Rml::Rectanglei scissorRect{};
    std::vector<Rml::CompiledFilterHandle> filters;
};
struct UniformPool {
    std::unique_ptr<Wgpu::Buffer> buffer;
    BindGroupRef bindGroup;
    WGPUBindGroupLayout layout = nullptr;
    uint32_t stride = UniformAlign;
    size_t capacity = 0;
};
struct LayerClip {
    Rml::LayerHandle id = 0;
    bool clipEnabled = false;
    uint8_t clipRef = 1;
};
struct FrameState {
    WGPUTextureView target = nullptr;
    Wgpu::TextureFormat format = Wgpu::TextureFormat::RGBA8Unorm;
    uint32_t width = 0, height = 0, drawIdx = 0, gradIdx = 0;
    std::array<float, 4> clearColor{};
    bool usesLayer0Tex = false;
    Wgpu::CommandList* cmds = nullptr;
    WGPURenderPassEncoder pass = nullptr;
    Rml::LayerHandle activeLayer = 0;
    std::vector<bool> layerCleared;
    std::vector<DrawUniform> draws;
    std::vector<GradientUniform> grads;
    std::vector<FilterUniform> filters;
};

glm::mat4 orthoProjection(uint32_t w, uint32_t h) {
    glm::mat4 m(1.0f);
    m[0][0] = 2.0f / float(w);
    m[1][1] = -2.0f / float(h);
    m[2][2] = 0.0f;
    m[3] = {-1.0f, 1.0f, 0.0f, 1.0f};
    return m;
}
std::string toLower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
    return out;
}
WGPUBindGroupLayout makeUniformLayout(WGPUDevice dev, uint64_t minSz, WGPUShaderStage vis, const char* lbl) {
    WGPUBindGroupLayoutEntry e{
        .binding = 0,
        .visibility = vis,
        .buffer = {.type = WGPUBufferBindingType_Uniform, .hasDynamicOffset = true, .minBindingSize = minSz}};
    WGPUBindGroupLayoutDescriptor d{.label = Wgpu::nativeString(lbl), .entryCount = 1, .entries = &e};
    return wgpuDeviceCreateBindGroupLayout(dev, &d);
}
WGPUPipelineLayout makePipeLayout(WGPUDevice dev, std::initializer_list<WGPUBindGroupLayout> l, const char* lbl) {
    WGPUPipelineLayoutDescriptor d{
        .label = Wgpu::nativeString(lbl), .bindGroupLayoutCount = l.size(), .bindGroupLayouts = l.begin()};
    return wgpuDeviceCreatePipelineLayout(dev, &d);
}
WGPUDepthStencilState makeDepthStencil(uint8_t mode) {
    static constexpr WGPUCompareFunction cmp[]{WGPUCompareFunction_Always, WGPUCompareFunction_Equal,
                                               WGPUCompareFunction_Always, WGPUCompareFunction_Equal};
    static constexpr WGPUStencilOperation pass[]{WGPUStencilOperation_Keep, WGPUStencilOperation_Keep,
                                                 WGPUStencilOperation_Replace, WGPUStencilOperation_IncrementClamp};
    const WGPUStencilFaceState f{cmp[mode & 3], WGPUStencilOperation_Keep, WGPUStencilOperation_Keep, pass[mode & 3]};
    return {.format = Wgpu::nativeFormat(Wgpu::TextureFormat::Depth24PlusStencil8),
            .depthWriteEnabled = WGPUOptionalBool_False,
            .depthCompare = WGPUCompareFunction_Always,
            .stencilFront = f,
            .stencilBack = f,
            .stencilReadMask = (mode == 1 || mode == 3) ? 0xFFu : 0u,
            .stencilWriteMask = (mode == 2 || mode == 3) ? 0xFFu : 0u};
}
void buildColorMatrix(std::string_view name, const Rml::Dictionary& params, glm::mat4& m, glm::vec4& bias) {
    m = glm::mat4(1.0f);
    bias = glm::vec4(0.0f);
    const float v = Rml::Get(params, "value", 1.0f);
    if (name == "brightness")
        m[0][0] = m[1][1] = m[2][2] = v;
    else if (name == "contrast") {
        m[0][0] = m[1][1] = m[2][2] = v;
        bias = glm::vec4(glm::vec3(0.5f * (1 - v)), 0);
    } else if (name == "invert") {
        m[0][0] = m[1][1] = m[2][2] = 1 - 2 * v;
        bias = glm::vec4(glm::vec3(v), 0);
    } else if (name == "grayscale" || name == "saturate") {
        const float k = (name == "grayscale") ? v : (1.0f - v), d = 1.0f - k;
        const glm::vec3 l(0.2126f * k, 0.7152f * k, 0.0722f * k);
        m[0] = {l.x + d, l.x, l.x, 0};
        m[1] = {l.y, l.y + d, l.y, 0};
        m[2] = {l.z, l.z, l.z + d, 0};
    } else if (name == "sepia") {
        m[0] = {1 - v + v * 0.393f, v * 0.349f, v * 0.272f, 0};
        m[1] = {v * 0.769f, 1 - v + v * 0.686f, v * 0.534f, 0};
        m[2] = {v * 0.189f, v * 0.168f, 1 - v + v * 0.131f, 0};
    } else if (name == "hue-rotate") {
        const float c = std::cos(v), s = std::sin(v);
        m[0] = {0.213f + 0.787f * c - 0.213f * s, 0.213f - 0.213f * c + 0.143f * s, 0.213f - 0.213f * c - 0.787f * s,
                0};
        m[1] = {0.715f - 0.715f * c - 0.715f * s, 0.715f + 0.285f * c + 0.140f * s, 0.715f - 0.715f * c + 0.715f * s,
                0};
        m[2] = {0.072f - 0.072f * c + 0.928f * s, 0.072f - 0.072f * c - 0.283f * s, 0.072f + 0.928f * c + 0.072f * s,
                0};
    } else if (name == "color-matrix")
        std::memcpy(glm::value_ptr(m), Rml::Get(params, "color_matrix", Rml::Matrix4f::Identity()).data(),
                    sizeof(glm::mat4));
}
bool writeImage(const std::filesystem::path& path, const std::string& ext, uint32_t w, uint32_t h, const uint8_t* px) {
    const std::string p = path.string();
    if (ext == ".png") return stbi_write_png(p.c_str(), int(w), int(h), 4, px, int(w) * 4) != 0;
    if (ext == ".jpg" || ext == ".jpeg") return stbi_write_jpg(p.c_str(), int(w), int(h), 4, px, 95) != 0;
    if (ext == ".bmp") return stbi_write_bmp(p.c_str(), int(w), int(h), 4, px) != 0;
    return ext == ".tga" && stbi_write_tga(p.c_str(), int(w), int(h), 4, px) != 0;
}
void closePass(WGPURenderPassEncoder& pass, Wgpu::CommandList& cmds) {
    if (!pass) return;
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    pass = nullptr;
    cmds.passEnded();
}
std::array<uint32_t, 4> clampScissor(bool sc, const Rml::Rectanglei& r, uint32_t w, uint32_t h) {
    if (!sc) return {0u, 0u, w, h};
    const uint32_t x0 = uint32_t(std::clamp(r.Left(), 0, int(w))), y0 = uint32_t(std::clamp(r.Top(), 0, int(h)));
    return {x0, y0, uint32_t(std::clamp(r.Right(), int(x0), int(w))) - x0,
            uint32_t(std::clamp(r.Bottom(), int(y0), int(h))) - y0};
}
bool applyScissor(WGPURenderPassEncoder pass, bool sc, const Rml::Rectanglei& r, uint32_t w, uint32_t h) {
    const auto [x0, y0, sw, sh] = clampScissor(sc, r, w, h);
    if (!sw || !sh) return false;
    wgpuRenderPassEncoderSetScissorRect(pass, x0, y0, sw, sh);
    return true;
}
void writeRgbaTex(Wgpu::Device& dev, Wgpu::Texture& tex, uint32_t w, uint32_t h, const void* px) {
    WGPUTexelCopyTextureInfo dst{.texture = tex.native(), .aspect = WGPUTextureAspect_All};
    WGPUTexelCopyBufferLayout lo{.bytesPerRow = w * 4, .rowsPerImage = h};
    WGPUExtent3D ext{w, h, 1};
    wgpuQueueWriteTexture(dev.queue(), &dst, px, size_t(w) * h * 4, &lo, &ext);
}
WGPURenderPassEncoder beginColorPass(Wgpu::CommandList& cmds, WGPUTextureView view, WGPULoadOp load = WGPULoadOp_Clear,
                                     WGPUColor clear = {}, const WGPURenderPassDepthStencilAttachment* ds = nullptr,
                                     WGPUTextureView resolve = nullptr) {
    WGPURenderPassColorAttachment col{.view = view,
                                      .depthSlice = WGPU_DEPTH_SLICE_UNDEFINED,
                                      .resolveTarget = resolve,
                                      .loadOp = load,
                                      .storeOp = WGPUStoreOp_Store,
                                      .clearValue = clear};
    WGPURenderPassDescriptor pd{.colorAttachmentCount = 1, .colorAttachments = &col, .depthStencilAttachment = ds};
    WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(cmds.encoder(), &pd);
    if (!p) throw Lattice::Exception<WgpuRenderer>("failed to begin Rgui render pass");
    cmds.passBegan();
    return p;
}
void copyTex(WGPUCommandEncoder enc, WGPUTexture src, WGPUOrigin3D org, WGPUTexture dst, uint32_t w, uint32_t h) {
    WGPUTexelCopyTextureInfo s{.texture = src, .origin = org, .aspect = WGPUTextureAspect_All};
    WGPUTexelCopyTextureInfo d{.texture = dst, .aspect = WGPUTextureAspect_All};
    WGPUExtent3D ext{w, h, 1};
    wgpuCommandEncoderCopyTextureToTexture(enc, &s, &d, &ext);
}
void drawIndexedGeom(WGPURenderPassEncoder p, const Geometry& g) {
    wgpuRenderPassEncoderSetVertexBuffer(p, 0, g.vertices->native(), 0, WGPU_WHOLE_SIZE);
    wgpuRenderPassEncoderSetIndexBuffer(p, g.indices->native(), WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
    wgpuRenderPassEncoderDrawIndexed(p, g.indexCount, 1, 0, 0, 0);
}

struct RendererData {
    Wgpu::Device& device;
    float dpiScale = 1.0f;
    WgpuRenderer::IconResolver iconResolver;
    std::unique_ptr<Wgpu::Shader> uiShader, filterShader, gradShader;
    WGPUBindGroupLayout textureLayout = nullptr;
    WGPUPipelineLayout uiPipeLayout = nullptr, filterPipeLayout2 = nullptr, filterPipeLayout3 = nullptr,
                       gradPipeLayout = nullptr;
    WGPUSampler sampler = nullptr;
    std::unordered_map<uint64_t, WGPURenderPipeline> pipelines;
    UniformPool drawUniforms, filterUniforms, gradUniforms;
    std::unique_ptr<TextureEntry> whiteTexture;
    std::vector<LayerSlot> layerPool;
    LayerSlot scratchA, scratchB, scratchC;
    uintptr_t nextGeometry = 1, nextTexture = 1, nextFilter = 1, nextShader = 1;
    Rml::LayerHandle nextLayer = 1;
    std::vector<LayerClip> layerStack{{}};
    std::unordered_map<Rml::CompiledGeometryHandle, std::unique_ptr<Geometry>> geometries;
    std::unordered_map<Rml::TextureHandle, std::unique_ptr<TextureEntry>> textures;
    std::unordered_map<Rml::CompiledFilterHandle, std::unique_ptr<FilterEntry>> filters;
    std::unordered_map<Rml::CompiledShaderHandle, std::unique_ptr<ShaderEntry>> shaders;
    std::vector<std::unique_ptr<Geometry>> retiredGeometries;
    std::vector<std::unique_ptr<TextureEntry>> retiredTextures;
    std::vector<std::unique_ptr<FilterEntry>> retiredFilters;
    std::vector<WGPUBindGroup> retiredBindGroups;
    bool scissorEnabled = false, hasTransform = false;
    Rml::Rectanglei scissorRect{};
    glm::mat4 currentTransform{1.0f};
    std::vector<RenderCmd> commands;
    explicit RendererData(Wgpu::Device& dev) : device(dev) {}
};

WGPUBindGroup makeTexBg(RendererData& s, WGPUTextureView view) {
    WGPUBindGroupEntry e[2]{{.binding = 0, .textureView = view}, {.binding = 1, .sampler = s.sampler}};
    WGPUBindGroupDescriptor d{
        .label = Wgpu::nativeString("rgui/tb"), .layout = s.textureLayout, .entryCount = 2, .entries = e};
    return wgpuDeviceCreateBindGroup(s.device.native(), &d);
}
void ensurePool(RendererData& s, UniformPool& pool, size_t count, const char* lbl) {
    if (count <= pool.capacity) return;
    size_t next = std::max<size_t>(32, pool.capacity * 2);
    while (next < count) next *= 2;
    if (pool.bindGroup) s.retiredBindGroups.push_back(pool.bindGroup.release());
    pool.buffer = std::make_unique<Wgpu::Buffer>(
        s.device,
        Wgpu::BufferDesc{next * pool.stride, Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination, lbl});
    WGPUBindGroupEntry e{.binding = 0, .buffer = pool.buffer->native(), .offset = 0, .size = pool.stride};
    WGPUBindGroupDescriptor d{.label = Wgpu::nativeString(lbl), .layout = pool.layout, .entryCount = 1, .entries = &e};
    pool.bindGroup.reset(wgpuDeviceCreateBindGroup(s.device.native(), &d));
    pool.capacity = next;
}
void flushRetired(RendererData& s) {
    s.retiredGeometries.clear();
    s.retiredTextures.clear();
    s.retiredFilters.clear();
    for (auto* bg : s.retiredBindGroups)
        if (bg) wgpuBindGroupRelease(bg);
    s.retiredBindGroups.clear();
}
enum PipeFlags : uint8_t { PfVb = 1, PfBlend = 2, PfColor = 4 };
void setPipe(RendererData& s, WGPURenderPassEncoder enc, uint64_t key, WGPUPipelineLayout pl, WGPUShaderModule mod,
             const char* vs, const char* fs, Wgpu::TextureFormat fmt, uint8_t flags, const WGPUDepthStencilState* ds,
             uint32_t samples = 1) {
    key |= (uint64_t(samples) << 56);
    auto it = s.pipelines.find(key);
    if (it == s.pipelines.end()) {
        static constexpr WGPUVertexAttribute attrs[3]{
            {.format = WGPUVertexFormat_Float32x2, .offset = offsetof(Rml::Vertex, position), .shaderLocation = 0},
            {.format = WGPUVertexFormat_Uint32, .offset = offsetof(Rml::Vertex, colour), .shaderLocation = 1},
            {.format = WGPUVertexFormat_Float32x2, .offset = offsetof(Rml::Vertex, tex_coord), .shaderLocation = 2}};
        static constexpr WGPUVertexBufferLayout vb{.stepMode = WGPUVertexStepMode_Vertex,
                                                   .arrayStride = sizeof(Rml::Vertex),
                                                   .attributeCount = 3,
                                                   .attributes = attrs};
        static constexpr WGPUBlendState blend{
            {WGPUBlendOperation_Add, WGPUBlendFactor_One, WGPUBlendFactor_OneMinusSrcAlpha},
            {WGPUBlendOperation_Add, WGPUBlendFactor_One, WGPUBlendFactor_OneMinusSrcAlpha}};
        const WGPUColorTargetState ct{.format = Wgpu::nativeFormat(fmt),
                                      .blend = (flags & PfBlend) ? &blend : nullptr,
                                      .writeMask =
                                          (flags & PfColor) ? WGPUColorWriteMask_All : WGPUColorWriteMask_None};
        const WGPUFragmentState frag{
            .module = mod, .entryPoint = Wgpu::nativeString(fs), .targetCount = 1, .targets = &ct};
        const WGPURenderPipelineDescriptor pd{.label = Wgpu::nativeString("rgui/pipe"),
                                              .layout = pl,
                                              .vertex = {.module = mod,
                                                         .entryPoint = Wgpu::nativeString(vs),
                                                         .bufferCount = (flags & PfVb) ? 1u : 0u,
                                                         .buffers = (flags & PfVb) ? &vb : nullptr},
                                              .primitive = {.topology = WGPUPrimitiveTopology_TriangleList},
                                              .depthStencil = ds,
                                              .multisample = {.count = samples, .mask = 0xFFFFFFFF},
                                              .fragment = &frag};
        WGPURenderPipeline p = wgpuDeviceCreateRenderPipeline(s.device.native(), &pd);
        if (!p) throw Lattice::Exception<WgpuRenderer>("failed to create Rgui pipeline");
        it = s.pipelines.emplace(key, p).first;
    }
    wgpuRenderPassEncoderSetPipeline(enc, it->second);
}
void ensureTex(RendererData& s, std::unique_ptr<Wgpu::Texture>& tex, BindGroupRef& bg, uint32_t w, uint32_t h,
               Wgpu::TextureFormat fmt, Wgpu::TextureUsage usage, const char* lbl) {
    if (tex && tex->width() == w && tex->height() == h && tex->format() == fmt) return;
    if (bg) s.retiredBindGroups.push_back(bg.release());
    tex = std::make_unique<Wgpu::Texture>(s.device, Wgpu::TextureDesc{w, h, 1, 1, fmt, usage, lbl});
    bg.reset(makeTexBg(s, tex->view()));
}
Rml::TextureHandle uploadRgba(RendererData& s, uint32_t w, uint32_t h, const uint8_t* rgba, AlphaMode alpha) {
    auto e = std::make_unique<TextureEntry>(TextureEntry{{}, {}, w, h, alpha, false});
    ensureTex(s, e->texture, e->bindGroup, w, h, Wgpu::TextureFormat::RGBA8Unorm,
              Wgpu::TextureUsage::TextureBinding | Wgpu::TextureUsage::CopyDestination, "rgui/tex");
    writeRgbaTex(s.device, *e->texture, w, h, rgba);
    const auto hnd = static_cast<Rml::TextureHandle>(s.nextTexture++);
    s.textures.emplace(hnd, std::move(e));
    return hnd;
}
Rml::TextureHandle uploadSvg(RendererData& s, std::unique_ptr<lunasvg::Document> doc, bool color, Rml::Vector2i& dims) {
    if (!doc) return 0;
    const int pw = std::max(1, int(std::lround((doc->width() > 0 ? doc->width() : 24.0f) * s.dpiScale)));
    const int ph = std::max(1, int(std::lround((doc->height() > 0 ? doc->height() : 24.0f) * s.dpiScale)));
    const auto bmp = doc->renderToBitmap(pw, ph, 0x00000000);
    if (bmp.isNull()) return 0;
    dims = {pw, ph};
    std::vector<uint8_t> rgba(size_t(pw) * ph * 4);
    for (int y = 0; y < ph; ++y) {
        const uint8_t* src = bmp.data() + size_t(y) * bmp.stride();
        uint8_t* dst = rgba.data() + size_t(y) * pw * 4;
        for (int x = 0; x < pw; ++x, src += 4, dst += 4) {
            const uint8_t a = src[3];
            dst[0] = color ? src[2] : a;
            dst[1] = color ? src[1] : a;
            dst[2] = color ? src[0] : a;
            dst[3] = a;
        }
    }
    return uploadRgba(s, uint32_t(pw), uint32_t(ph), rgba.data(), AlphaMode::Premultiplied);
}
constexpr auto RtTexUsage = Wgpu::TextureUsage::RenderAttachment | Wgpu::TextureUsage::TextureBinding |
                            Wgpu::TextureUsage::CopySource | Wgpu::TextureUsage::CopyDestination;
void ensureLayers(RendererData& s, uint32_t count, Wgpu::TextureFormat fmt, uint32_t w, uint32_t h, bool needL0) {
    if (s.layerPool.size() < count) s.layerPool.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        auto& sl = s.layerPool[i];
        if (i > 0 || needL0) ensureTex(s, sl.color, sl.bindGroup, w, h, fmt, RtTexUsage, "rgui/layer");
        sl.msaaColor.ensure(s.device, w, h, fmt, "rgui/msaa");
        sl.msaaDepthStencil.ensure(s.device, w, h, Wgpu::TextureFormat::Depth24PlusStencil8, "rgui/ds");
    }
}
void ensureScratches(RendererData& s, Wgpu::TextureFormat fmt, uint32_t w, uint32_t h, bool need3) {
    for (auto* sl : {&s.scratchA, &s.scratchB, need3 ? &s.scratchC : nullptr})
        if (sl) ensureTex(s, sl->color, sl->bindGroup, w, h, fmt, RtTexUsage, "rgui/scratch");
}
void openLayer(RendererData& s, FrameState& fs, Rml::LayerHandle layer) {
    if (fs.pass && fs.activeLayer == layer) return;
    closePass(fs.pass, *fs.cmds);
    const bool first = !fs.layerCleared[layer];
    fs.layerCleared[layer] = true;
    const WGPUColor clr =
        layer ? WGPUColor{} : WGPUColor{fs.clearColor[0], fs.clearColor[1], fs.clearColor[2], fs.clearColor[3]};
    const WGPURenderPassDepthStencilAttachment ds{.view = s.layerPool[layer].msaaDepthStencil.view,
                                                  .depthLoadOp = WGPULoadOp_Clear,
                                                  .depthStoreOp = WGPUStoreOp_Discard,
                                                  .depthClearValue = 1.0f,
                                                  .stencilLoadOp = first ? WGPULoadOp_Clear : WGPULoadOp_Load,
                                                  .stencilStoreOp = WGPUStoreOp_Store};
    WGPUTextureView resolve = (layer == 0 && !fs.usesLayer0Tex) ? fs.target : s.layerPool[layer].color->view();
    fs.pass = beginColorPass(*fs.cmds, s.layerPool[layer].msaaColor.view, first ? WGPULoadOp_Clear : WGPULoadOp_Load,
                             clr, &ds, resolve);
    wgpuRenderPassEncoderSetViewport(fs.pass, 0, 0, float(fs.width), float(fs.height), 0, 1);
    fs.activeLayer = layer;
}
void drawQuad(RendererData& s, FrameState& fs, WGPURenderPassEncoder p, uint64_t pk, const char* entry, bool blend,
              WGPUBindGroup srcBg, WGPUBindGroup maskBg, const FilterUniform& uData, const WGPUDepthStencilState* ds,
              uint32_t samples = 1) {
    const uint32_t dyn = uint32_t(fs.filters.size()) * UniformAlign;
    fs.filters.push_back(uData);
    setPipe(s, p, pk, maskBg ? s.filterPipeLayout3 : s.filterPipeLayout2, s.filterShader->native(), "vs_quad", entry,
            fs.format, PfColor | (blend ? PfBlend : 0), ds, samples);
    wgpuRenderPassEncoderSetBindGroup(p, 0, s.filterUniforms.bindGroup, 1, &dyn);
    wgpuRenderPassEncoderSetBindGroup(p, 1, srcBg, 0, nullptr);
    if (maskBg) wgpuRenderPassEncoderSetBindGroup(p, 2, maskBg, 0, nullptr);
    wgpuRenderPassEncoderDraw(p, 3, 1, 0, 0);
}
void runFilterPass(RendererData& s, FrameState& fs, const char* entry, WGPUTextureView dstView, WGPUBindGroup srcBg,
                   WGPUBindGroup maskBg, const FilterUniform& uData) {
    WGPURenderPassEncoder p = beginColorPass(*fs.cmds, dstView);
    const uint64_t pk = 0x400000000000ull | (uint64_t(fs.format) << 36) | (uint64_t(maskBg != nullptr) << 32) |
                        (std::hash<std::string_view>{}(entry) & 0xFFFFFFFFull);
    drawQuad(s, fs, p, pk, entry, false, srcBg, maskBg, uData, nullptr);
    closePass(p, *fs.cmds);
}
void blur2Pass(RendererData& s, FrameState& fs, float sigma, WGPUBindGroup srcBg, LayerSlot& mid, LayerSlot& dst) {
    const float r = float(std::clamp(int(std::ceil(sigma * 3.0f)), 1, 24));
    runFilterPass(s, fs, "fs_blur", mid.color->view(), srcBg, nullptr,
                  {.param0 = {1.0f / fs.width, 0, r, sigma}, .bias = {0, 0, 1, 1}});
    runFilterPass(s, fs, "fs_blur", dst.color->view(), mid.bindGroup, nullptr,
                  {.param0 = {0, 1.0f / fs.height, r, sigma}, .bias = {0, 0, 1, 1}});
}
void applyFilterStep(RendererData& s, FrameState& fs, const FilterEntry& f, LayerSlot*& cur, LayerSlot*& alt) {
    if (f.kind == FilterKind::Blur) {
        if (f.param > 0.05f) blur2Pass(s, fs, f.param, cur->bindGroup, *alt, *cur);
        return;
    }
    if (f.kind == FilterKind::Opacity)
        runFilterPass(s, fs, "fs_copy", alt->color->view(), cur->bindGroup, nullptr, {.param0 = {f.param, 0, 0, 0}});
    else if (f.kind == FilterKind::DropShadow) {
        if (f.param > 0.05f) blur2Pass(s, fs, f.param, cur->bindGroup, *alt, s.scratchC);
        runFilterPass(s, fs, "fs_shadow", alt->color->view(), cur->bindGroup,
                      f.param > 0.05f ? s.scratchC.bindGroup : cur->bindGroup,
                      {.param0 = {f.offset.x / float(fs.width), f.offset.y / float(fs.height), 0, 0},
                       .color = f.color,
                       .bias = {0, 0, 1, 1}});
    } else if (f.kind == FilterKind::ColorMatrix)
        runFilterPass(s, fs, "fs_color_matrix", alt->color->view(), cur->bindGroup, nullptr,
                      {.matrix = f.matrix, .bias = f.bias});
    else if (f.kind == FilterKind::Mask && f.maskGroup)
        runFilterPass(s, fs, "fs_mask", alt->color->view(), cur->bindGroup, f.maskGroup, {});
    else
        return;
    std::swap(cur, alt);
}
void execComposite(RendererData& s, FrameState& fs, const RenderCmd& cmd) {
    if (cmd.filters.empty() && cmd.srcLayer != cmd.dstLayer) return;
    bool need3 = false;
    for (const auto fh : cmd.filters)
        if (const auto it = s.filters.find(fh);
            it != s.filters.end() && it->second->kind == FilterKind::DropShadow && it->second->param > 0.05f)
            need3 = true;
    ensureScratches(s, fs.format, fs.width, fs.height, need3);
    LayerSlot *cur = &s.scratchA, *alt = &s.scratchB;
    runFilterPass(s, fs, "fs_copy", cur->color->view(), s.layerPool[cmd.srcLayer].bindGroup, nullptr, {});
    for (const auto fh : cmd.filters)
        if (const auto it = s.filters.find(fh); it != s.filters.end() && it->second->kind != FilterKind::Passthrough)
            applyFilterStep(s, fs, *it->second, cur, alt);
    if (cur != &s.scratchA)
        copyTex(fs.cmds->encoder(), cur->color->native(), {0, 0, 0}, s.scratchA.color->native(), fs.width, fs.height);
}
void execSaveLayer(RendererData& s, FrameState& fs, const RenderCmd& cmd) {
    auto& srcTex = s.layerPool[cmd.srcLayer].color;
    if (!srcTex) return;
    const auto usage = Wgpu::TextureUsage::TextureBinding | Wgpu::TextureUsage::CopyDestination;
    if (cmd.kind == CmdKind::SaveMask) {
        if (const auto it = s.filters.find(cmd.handle); it != s.filters.end()) {
            ensureTex(s, it->second->maskTex, it->second->maskGroup, fs.width, fs.height, fs.format, usage,
                      "rgui/mask");
            copyTex(fs.cmds->encoder(), srcTex->native(), {0, 0, 0}, it->second->maskTex->native(), fs.width,
                    fs.height);
        }
        return;
    }
    const auto it = s.textures.find(cmd.handle);
    if (it == s.textures.end()) return;
    const auto [sx, sy, cw0, ch0] = clampScissor(cmd.scissor, cmd.scissorRect, fs.width, fs.height);
    const uint32_t cw = std::max(1u, cw0), ch = std::max(1u, ch0);
    auto& te = *it->second;
    te.width = cw;
    te.height = ch;
    ensureTex(s, te.texture, te.bindGroup, cw, ch, fs.format, usage, "rgui/saved");
    copyTex(fs.cmds->encoder(), srcTex->native(), {sx, sy, 0}, te.texture->native(), cw, ch);
}
void execMeshCmd(RendererData& s, FrameState& fs, const RenderCmd& cmd) {
    if (cmd.kind == CmdKind::StencilClear) {
        wgpuRenderPassEncoderSetScissorRect(fs.pass, 0, 0, fs.width, fs.height);
        const WGPUDepthStencilState ds = makeDepthStencil(uint8_t(StencilMode::WriteReplace));
        setPipe(s, fs.pass, 0x2000000ull | uint64_t(fs.format), s.uiPipeLayout, s.uiShader->native(), "vs_fullscreen",
                "fs_nop", fs.format, 0, &ds, MsaaSamples);
        const uint32_t dyn0 = 0;
        wgpuRenderPassEncoderSetBindGroup(fs.pass, 0, s.drawUniforms.bindGroup, 1, &dyn0);
        wgpuRenderPassEncoderSetBindGroup(fs.pass, 1, s.whiteTexture->bindGroup, 0, nullptr);
        wgpuRenderPassEncoderSetStencilReference(fs.pass, cmd.stencilRef);
        wgpuRenderPassEncoderDraw(fs.pass, 3, 1, 0, 0);
        return;
    }
    const auto gIt = s.geometries.find(cmd.handle);
    const bool stDraw = cmd.kind == CmdKind::StencilDraw;
    if (gIt == s.geometries.end() ||
        !applyScissor(fs.pass, !stDraw && cmd.scissor, cmd.scissorRect, fs.width, fs.height)) {
        fs.drawIdx += cmd.kind != CmdKind::DrawShader;
        fs.gradIdx += cmd.kind == CmdKind::DrawShader && s.shaders.contains(cmd.texture);
        return;
    }
    const WGPUDepthStencilState ds = makeDepthStencil(uint8_t(cmd.stencil));
    if (cmd.kind == CmdKind::DrawShader) {
        const auto sIt = s.shaders.find(cmd.texture);
        if (sIt == s.shaders.end()) return;
        const auto k = sIt->second->kind;
        const uint32_t dyn = (fs.gradIdx++) * GradAlign;
        setPipe(s, fs.pass, 0x5000000ull | (uint64_t(fs.format) << 16) | (uint64_t(k) << 8) | uint64_t(cmd.stencil),
                s.gradPipeLayout, s.gradShader->native(), "vs_grad",
                k == GradKind::Radial ? "fs_radial" : (k == GradKind::Conic ? "fs_conic" : "fs_linear"), fs.format,
                PfVb | PfBlend | PfColor, &ds, MsaaSamples);
        wgpuRenderPassEncoderSetBindGroup(fs.pass, 0, s.gradUniforms.bindGroup, 1, &dyn);
    } else {
        AlphaMode alpha = AlphaMode::Premultiplied;
        WGPUBindGroup texBg = s.whiteTexture->bindGroup;
        if (!stDraw && cmd.texture)
            if (const auto tIt = s.textures.find(cmd.texture); tIt != s.textures.end() && tIt->second->bindGroup) {
                texBg = tIt->second->bindGroup;
                alpha = tIt->second->alpha;
            }
        const uint32_t dyn = (fs.drawIdx++) * UniformAlign;
        const char* fsE =
            stDraw ? "fs_nop"
                   : (alpha == AlphaMode::Straight ? "fs_straight" : (alpha == AlphaMode::Opaque ? "fs_opaque" : "fs"));
        setPipe(s, fs.pass,
                0x1000000ull | (uint64_t(fs.format) << 16) | ((stDraw ? 0xFFull : uint64_t(alpha)) << 8) |
                    uint64_t(cmd.stencil),
                s.uiPipeLayout, s.uiShader->native(), "vs", fsE, fs.format, PfVb | (stDraw ? 0 : (PfBlend | PfColor)),
                &ds, MsaaSamples);
        wgpuRenderPassEncoderSetBindGroup(fs.pass, 0, s.drawUniforms.bindGroup, 1, &dyn);
        wgpuRenderPassEncoderSetBindGroup(fs.pass, 1, texBg, 0, nullptr);
    }
    if (cmd.stencil != StencilMode::Disabled) wgpuRenderPassEncoderSetStencilReference(fs.pass, cmd.stencilRef);
    drawIndexedGeom(fs.pass, *gIt->second);
}
void execFrame(RendererData& s, FrameState& fs) {
    for (const auto& cmd : s.commands) {
        if (cmd.kind == CmdKind::Composite) {
            closePass(fs.pass, *fs.cmds);
            execComposite(s, fs, cmd);
            openLayer(s, fs, cmd.dstLayer);
            if (!applyScissor(fs.pass, cmd.scissor, cmd.scissorRect, fs.width, fs.height)) continue;
            const WGPUDepthStencilState ds = makeDepthStencil(uint8_t(cmd.stencil));
            if (cmd.stencil == StencilMode::TestEqual)
                wgpuRenderPassEncoderSetStencilReference(fs.pass, cmd.stencilRef);
            drawQuad(s, fs, fs.pass,
                     0x3000000ull | (uint64_t(fs.format) << 16) | (uint64_t(cmd.blend) << 8) | uint64_t(cmd.stencil),
                     "fs_copy", cmd.blend == Rml::BlendMode::Blend,
                     (cmd.filters.empty() && cmd.srcLayer != cmd.dstLayer) ? s.layerPool[cmd.srcLayer].bindGroup
                                                                           : s.scratchA.bindGroup,
                     nullptr, {}, &ds, MsaaSamples);
        } else if (cmd.kind == CmdKind::SaveTex || cmd.kind == CmdKind::SaveMask) {
            closePass(fs.pass, *fs.cmds);
            execSaveLayer(s, fs, cmd);
        } else {
            openLayer(s, fs, cmd.srcLayer);
            execMeshCmd(s, fs, cmd);
        }
    }
    if (!fs.layerCleared[0]) openLayer(s, fs, 0);
    closePass(fs.pass, *fs.cmds);
    if (fs.usesLayer0Tex) {
        WGPURenderPassEncoder p = beginColorPass(*fs.cmds, fs.target);
        drawQuad(s, fs, p, 0x4000000ull | uint64_t(fs.format), "fs_copy", false, s.layerPool[0].bindGroup, nullptr, {},
                 nullptr);
        closePass(p, *fs.cmds);
    }
}
void pushScopedCmd(RendererData& s, CmdKind kind, uintptr_t h, Rml::TextureHandle tex, Rml::Vector2f tr, StencilMode st,
                   uint8_t ref) {
    RenderCmd c{.kind = kind,
                .handle = h,
                .texture = tex,
                .srcLayer = s.layerStack.back().id,
                .stencil = st,
                .stencilRef = ref,
                .translation = tr,
                .transform = s.hasTransform ? s.currentTransform : glm::mat4(1.0f),
                .scissor = s.scissorEnabled,
                .scissorRect = s.scissorRect};
    s.commands.push_back(std::move(c));
}

template<typename T>
void writePool(Wgpu::Device& dev, UniformPool& pool, const std::vector<T>& items) {
    if (items.empty()) return;
    std::vector<std::byte> staged(items.size() * pool.stride);
    for (size_t i = 0; i < items.size(); ++i) std::memcpy(staged.data() + i * pool.stride, &items[i], sizeof(T));
    dev.writeBuffer(*pool.buffer, 0, staged);
}

template<typename Map, typename Vec, typename Key>
void retireEntry(Map& map, Vec& retired, Key key) {
    if (const auto it = map.find(key); it != map.end()) {
        retired.push_back(std::move(it->second));
        map.erase(it);
    }
}

} // namespace

struct WgpuRenderer::Impl : RendererData {
    explicit Impl(Wgpu::Device& dev, std::filesystem::path shaderPath);
    ~Impl();
};

WgpuRenderer::Impl::Impl(Wgpu::Device& dev, std::filesystem::path shaderPath) : RendererData(dev) {
    const auto dir = shaderPath.empty() ? std::filesystem::path(RGUI_SHADERS) : shaderPath.parent_path();
    auto load = [&](std::filesystem::path f, const char* k, size_t v, const char* t, const char* l) {
        const std::string src = Wgpu::readShader(f);
        Wgpu::requireShaderConstant(src, k, int64_t(v), t);
        return std::make_unique<Wgpu::Shader>(device, Wgpu::ShaderDesc{src, l});
    };
    uiShader = load(shaderPath.empty() ? dir / "Ui.wgsl" : std::move(shaderPath), "VERTEX_STRIDE", sizeof(Rml::Vertex),
                    "Ui", "rgui/ui");
    filterShader = load(dir / "Filter.wgsl", "FILTER_UNIFORM_SIZE", sizeof(FilterUniform), "Filter", "rgui/flt");
    gradShader = load(dir / "Gradient.wgsl", "GRADIENT_UNIFORM_SIZE", sizeof(GradientUniform), "Gradient", "rgui/grad");
    WGPUDevice nd = device.native();
    const auto vf = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    drawUniforms.layout = makeUniformLayout(nd, sizeof(DrawUniform), WGPUShaderStage_Vertex, "rgui/u");
    WGPUBindGroupLayoutEntry te[2]{
        {.binding = 0,
         .visibility = WGPUShaderStage_Fragment,
         .texture = {.sampleType = WGPUTextureSampleType_Float, .viewDimension = WGPUTextureViewDimension_2D}},
        {.binding = 1, .visibility = WGPUShaderStage_Fragment, .sampler = {.type = WGPUSamplerBindingType_Filtering}}};
    WGPUBindGroupLayoutDescriptor td{.label = Wgpu::nativeString("rgui/tl"), .entryCount = 2, .entries = te};
    textureLayout = wgpuDeviceCreateBindGroupLayout(nd, &td);
    filterUniforms.layout = makeUniformLayout(nd, sizeof(FilterUniform), vf, "rgui/fu");
    gradUniforms = {.layout = makeUniformLayout(nd, sizeof(GradientUniform), vf, "rgui/gu"), .stride = GradAlign};
    uiPipeLayout = makePipeLayout(nd, {drawUniforms.layout, textureLayout}, "rgui/ui-pl");
    filterPipeLayout2 = makePipeLayout(nd, {filterUniforms.layout, textureLayout}, "rgui/f2-pl");
    filterPipeLayout3 = makePipeLayout(nd, {filterUniforms.layout, textureLayout, textureLayout}, "rgui/f3-pl");
    gradPipeLayout = makePipeLayout(nd, {gradUniforms.layout}, "rgui/g-pl");
    WGPUSamplerDescriptor sd{.label = Wgpu::nativeString("rgui/samp"),
                             .addressModeU = WGPUAddressMode_ClampToEdge,
                             .addressModeV = WGPUAddressMode_ClampToEdge,
                             .addressModeW = WGPUAddressMode_ClampToEdge,
                             .magFilter = WGPUFilterMode_Linear,
                             .minFilter = WGPUFilterMode_Linear,
                             .mipmapFilter = WGPUMipmapFilterMode_Nearest,
                             .maxAnisotropy = 1};
    sampler = wgpuDeviceCreateSampler(nd, &sd);
    static constexpr uint8_t white[4]{255, 255, 255, 255};
    whiteTexture = std::make_unique<TextureEntry>();
    ensureTex(*this, whiteTexture->texture, whiteTexture->bindGroup, 1, 1, Wgpu::TextureFormat::RGBA8Unorm,
              Wgpu::TextureUsage::TextureBinding | Wgpu::TextureUsage::CopyDestination, "rgui/white");
    writeRgbaTex(device, *whiteTexture->texture, 1, 1, white);
    ensurePool(*this, drawUniforms, 64, "rgui/uniforms");
    ensurePool(*this, filterUniforms, 32, "rgui/filter-u");
    ensurePool(*this, gradUniforms, 32, "rgui/grad-u");
}

WgpuRenderer::Impl::~Impl() {
    flushRetired(*this);
    if (sampler) wgpuSamplerRelease(sampler);
    for (auto& [_, p] : pipelines)
        if (p) wgpuRenderPipelineRelease(p);
    for (auto* pl : {uiPipeLayout, filterPipeLayout2, filterPipeLayout3, gradPipeLayout})
        if (pl) wgpuPipelineLayoutRelease(pl);
    for (auto* l : {drawUniforms.layout, textureLayout, filterUniforms.layout, gradUniforms.layout})
        if (l) wgpuBindGroupLayoutRelease(l);
}

WgpuRenderer::WgpuRenderer(Wgpu::Device& device, std::filesystem::path shaderPath)
    : impl_(std::make_unique<Impl>(device, std::move(shaderPath))) {}
WgpuRenderer::~WgpuRenderer() = default;
void WgpuRenderer::setDpiScale(float scale) noexcept { impl_->dpiScale = std::max(0.25f, scale); }
void WgpuRenderer::setIconResolver(IconResolver resolver) { impl_->iconResolver = std::move(resolver); }
void WgpuRenderer::EnableScissorRegion(bool enable) { impl_->scissorEnabled = enable; }
void WgpuRenderer::SetScissorRegion(Rml::Rectanglei region) { impl_->scissorRect = region; }
void WgpuRenderer::EnableClipMask(bool enable) { impl_->layerStack.back().clipEnabled = enable; }
void WgpuRenderer::ReleaseShader(Rml::CompiledShaderHandle shader) { impl_->shaders.erase(shader); }

Rml::CompiledGeometryHandle WgpuRenderer::CompileGeometry(Rml::Span<const Rml::Vertex> v, Rml::Span<const int> idx) {
    if (v.empty() || idx.empty()) return 0;
    auto makeBuf = [&](size_t bytes, Wgpu::BufferUsage u, const char* lbl, const void* data) {
        auto b = std::make_unique<Wgpu::Buffer>(
            impl_->device, Wgpu::BufferDesc{(bytes + 3) & ~3ull, u | Wgpu::BufferUsage::CopyDestination, lbl});
        impl_->device.writeBuffer(*b, 0, std::as_bytes(std::span(static_cast<const std::byte*>(data), bytes)));
        return b;
    };
    auto g = std::make_unique<Geometry>();
    g->vertices = makeBuf(v.size() * sizeof(Rml::Vertex), Wgpu::BufferUsage::Vertex, "rgui/vb", v.data());
    g->indices = makeBuf(idx.size() * sizeof(int), Wgpu::BufferUsage::Index, "rgui/ib", idx.data());
    g->indexCount = uint32_t(idx.size());
    const auto h = static_cast<Rml::CompiledGeometryHandle>(impl_->nextGeometry++);
    impl_->geometries.emplace(h, std::move(g));
    return h;
}
void WgpuRenderer::RenderGeometry(Rml::CompiledGeometryHandle g, Rml::Vector2f tr, Rml::TextureHandle tex) {
    if (!g) return;
    const auto& lc = impl_->layerStack.back();
    pushScopedCmd(*impl_, CmdKind::Draw, g, tex, tr, lc.clipEnabled ? StencilMode::TestEqual : StencilMode::Disabled,
                  lc.clipRef);
}
void WgpuRenderer::ReleaseGeometry(Rml::CompiledGeometryHandle g) {
    retireEntry(impl_->geometries, impl_->retiredGeometries, g);
}

Rml::TextureHandle WgpuRenderer::LoadTexture(Rml::Vector2i& dims, const Rml::String& source) {
    if (source.starts_with("external://")) {
        uint64_t id = 0;
        const auto sv = std::string_view(source).substr(11);
        const auto [p, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), id);
        const auto it = (ec == std::errc{} && p == sv.data() + sv.size()) ? impl_->textures.find(Rml::TextureHandle(id))
                                                                          : impl_->textures.end();
        if (it == impl_->textures.end() || !it->second->external) return 0;
        dims = {int(it->second->width), int(it->second->height)};
        return it->first;
    }
    if (source.starts_with("icon://")) {
        const auto res = impl_->iconResolver ? impl_->iconResolver(std::string_view(source).substr(7)) : std::nullopt;
        if (!res || res->empty()) return 0;
        const bool xml = res->starts_with("svg:") || res->find('<') != std::string::npos;
        return LoadTexture(dims, xml && !res->starts_with("svg:") ? "svg:" + *res : *res);
    }
    if (source.starts_with("svg:"))
        return uploadSvg(*impl_, lunasvg::Document::loadFromData(source.data() + 4, source.size() - 4), false, dims);
    std::filesystem::path p(source);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(p, ec)) p = RmlSession::resolveConfig(p);
    if (!std::filesystem::is_regular_file(p, ec)) return 0;
    const std::string lower = toLower(p.generic_string());
    if (lower.ends_with(".svg"))
        return uploadSvg(*impl_, lunasvg::Document::loadFromFile(p.string()), lower.ends_with(".color.svg"), dims);
    int w = 0, h = 0, ch = 0;
    std::unique_ptr<uint8_t, decltype(&stbi_image_free)> px(stbi_load(p.string().c_str(), &w, &h, &ch, 4),
                                                            stbi_image_free);
    if (!px || w <= 0 || h <= 0) return 0;
    for (size_t i = 0, n = size_t(w) * h * 4; i < n; i += 4)
        for (int c = 0; c < 3; ++c) px.get()[i + c] = uint8_t((px.get()[i + c] * px.get()[i + 3] + 127) / 255);
    dims = {w, h};
    return uploadRgba(*impl_, uint32_t(w), uint32_t(h), px.get(), AlphaMode::Premultiplied);
}
Rml::TextureHandle WgpuRenderer::GenerateTexture(Rml::Span<const Rml::byte> src, Rml::Vector2i dims) {
    return (src.empty() || dims.x <= 0 || dims.y <= 0)
               ? 0
               : uploadRgba(*impl_, uint32_t(dims.x), uint32_t(dims.y), src.data(), AlphaMode::Premultiplied);
}
void WgpuRenderer::ReleaseTexture(Rml::TextureHandle tex) {
    if (const auto it = impl_->textures.find(tex); it != impl_->textures.end() && !it->second->external)
        retireEntry(impl_->textures, impl_->retiredTextures, tex);
}

Rml::TextureHandle WgpuRenderer::registerExternalTexture(WGPUTextureView view, uint32_t w, uint32_t h,
                                                         AlphaMode alpha) {
    if (!view || !w || !h) return 0;
    auto entry = std::make_unique<TextureEntry>(TextureEntry{nullptr, {}, w, h, alpha, true});
    entry->bindGroup.reset(makeTexBg(*impl_, view));
    const auto hnd = static_cast<Rml::TextureHandle>(impl_->nextTexture++);
    impl_->textures.emplace(hnd, std::move(entry));
    return hnd;
}
void WgpuRenderer::updateExternalTexture(Rml::TextureHandle handle, WGPUTextureView view, uint32_t w, uint32_t h) {
    const auto it = impl_->textures.find(handle);
    if (it == impl_->textures.end() || !it->second->external || !view || !w || !h) return;
    if (it->second->bindGroup) impl_->retiredBindGroups.push_back(it->second->bindGroup.release());
    it->second->width = w;
    it->second->height = h;
    it->second->bindGroup.reset(makeTexBg(*impl_, view));
}
void WgpuRenderer::unregisterExternalTexture(Rml::TextureHandle handle) {
    if (const auto it = impl_->textures.find(handle); it != impl_->textures.end() && it->second->external)
        retireEntry(impl_->textures, impl_->retiredTextures, handle);
}

void WgpuRenderer::RenderToClipMask(Rml::ClipMaskOperation op, Rml::CompiledGeometryHandle g, Rml::Vector2f tr) {
    if (!g) return;
    auto& lc = impl_->layerStack.back();
    if (op == Rml::ClipMaskOperation::Set || op == Rml::ClipMaskOperation::SetInverse) {
        const uint8_t clr = (op == Rml::ClipMaskOperation::SetInverse) ? 1 : 0;
        impl_->commands.push_back(
            {CmdKind::StencilClear, 0, 0, lc.id, 0, Rml::BlendMode::Blend, StencilMode::Disabled, clr});
        lc.clipRef = 1;
        pushScopedCmd(*impl_, CmdKind::StencilDraw, g, 0, tr, StencilMode::WriteReplace, uint8_t(1 - clr));
    } else {
        pushScopedCmd(*impl_, CmdKind::StencilDraw, g, 0, tr, StencilMode::IntersectIncr, lc.clipRef);
        lc.clipRef = uint8_t(std::min<int>(255, int(lc.clipRef) + 1));
    }
}
void WgpuRenderer::SetTransform(const Rml::Matrix4f* transform) {
    impl_->hasTransform = (transform != nullptr);
    if (transform) std::memcpy(glm::value_ptr(impl_->currentTransform), transform->data(), sizeof(glm::mat4));
}
Rml::LayerHandle WgpuRenderer::PushLayer() {
    const Rml::LayerHandle id = impl_->nextLayer++;
    impl_->layerStack.push_back({id, false, 1});
    return id;
}
void WgpuRenderer::CompositeLayers(Rml::LayerHandle src, Rml::LayerHandle dst, Rml::BlendMode blend,
                                   Rml::Span<const Rml::CompiledFilterHandle> filters) {
    bool clipOn = false;
    uint8_t clipRef = 1;
    for (const auto& lc : impl_->layerStack)
        if (lc.id == dst) {
            clipOn = lc.clipEnabled;
            clipRef = lc.clipRef;
        }
    RenderCmd cmd{.kind = CmdKind::Composite,
                  .srcLayer = src,
                  .dstLayer = dst,
                  .blend = blend,
                  .stencil = clipOn ? StencilMode::TestEqual : StencilMode::Disabled,
                  .stencilRef = clipRef,
                  .scissor = impl_->scissorEnabled,
                  .scissorRect = impl_->scissorRect};
    cmd.filters.assign(filters.begin(), filters.end());
    impl_->commands.push_back(std::move(cmd));
}
void WgpuRenderer::PopLayer() {
    if (impl_->layerStack.size() > 1) impl_->layerStack.pop_back();
}

Rml::TextureHandle WgpuRenderer::SaveLayerAsTexture() {
    auto entry = std::make_unique<TextureEntry>();
    if (impl_->scissorEnabled) {
        entry->width = uint32_t(std::max(1, impl_->scissorRect.Width()));
        entry->height = uint32_t(std::max(1, impl_->scissorRect.Height()));
    }
    const auto hnd = static_cast<Rml::TextureHandle>(impl_->nextTexture++);
    impl_->textures.emplace(hnd, std::move(entry));
    pushScopedCmd(*impl_, CmdKind::SaveTex, hnd, 0, {}, StencilMode::Disabled, 0);
    return hnd;
}
Rml::CompiledFilterHandle WgpuRenderer::SaveLayerAsMaskImage() {
    auto f = std::make_unique<FilterEntry>();
    f->kind = FilterKind::Mask;
    const auto hnd = static_cast<Rml::CompiledFilterHandle>(impl_->nextFilter++);
    impl_->filters.emplace(hnd, std::move(f));
    impl_->commands.push_back({CmdKind::SaveMask, hnd, 0, impl_->layerStack.back().id});
    return hnd;
}
Rml::CompiledFilterHandle WgpuRenderer::CompileFilter(const Rml::String& name, const Rml::Dictionary& params) {
    auto f = std::make_unique<FilterEntry>();
    if (name == "opacity") {
        f->kind = FilterKind::Opacity;
        f->param = Rml::Get(params, "value", 1.0f);
    } else if (name == "blur") {
        f->kind = FilterKind::Blur;
        f->param = Rml::Get(params, "sigma", 0.0f);
    } else if (name == "drop-shadow") {
        f->kind = FilterKind::DropShadow;
        f->param = Rml::Get(params, "sigma", 0.0f);
        const auto off = Rml::Get(params, "offset", Rml::Vector2f{0, 0});
        f->offset = {off.x, off.y};
        const auto c = Rml::Get(params, "color", Rml::Colourb{0, 0, 0, 255});
        const float a = c.alpha / 255.0f;
        f->color = {(c.red / 255.0f) * a, (c.green / 255.0f) * a, (c.blue / 255.0f) * a, a};
    } else if (name != "passthrough") {
        f->kind = FilterKind::ColorMatrix;
        buildColorMatrix(name, params, f->matrix, f->bias);
    }
    const auto hnd = static_cast<Rml::CompiledFilterHandle>(impl_->nextFilter++);
    impl_->filters.emplace(hnd, std::move(f));
    return hnd;
}
void WgpuRenderer::ReleaseFilter(Rml::CompiledFilterHandle filter) {
    retireEntry(impl_->filters, impl_->retiredFilters, filter);
}
Rml::CompiledShaderHandle WgpuRenderer::CompileShader(const Rml::String& name, const Rml::Dictionary& params) {
    auto s = std::make_unique<ShaderEntry>();
    const bool rep = Rml::Get(params, "repeating", name.starts_with("repeating-"));
    const auto pt = [&](const char* k, glm::vec2 d) {
        const auto v = Rml::Get(params, k, Rml::Vector2f{d.x, d.y});
        return glm::vec2{v.x, v.y};
    };
    float lenOrAng = 0.0f;
    if (name.find("radial") != Rml::String::npos) {
        s->kind = GradKind::Radial;
        s->base.p0 = pt("center", {0.5f, 0.5f});
        s->base.p1 = pt("radius", {0.5f, 0.5f});
    } else if (name.find("conic") != Rml::String::npos) {
        s->kind = GradKind::Conic;
        s->base.p0 = pt("center", {0.5f, 0.5f});
        lenOrAng = Rml::Get(params, "angle", 0.0f);
    } else {
        s->base.p0 = pt("p0", {0, 0});
        s->base.p1 = pt("p1", {1, 0}) - s->base.p0;
        lenOrAng = Rml::Get(params, "length", glm::length(s->base.p1));
    }
    const auto stops = Rml::Get(params, "color_stop_list", Rml::ColorStopList{});
    const size_t n = std::min<size_t>(16, stops.size());
    for (size_t i = 0; i < n; ++i) {
        const auto& st = stops[i];
        s->base.colors[i] = {st.color.red / 255.0f, st.color.green / 255.0f, st.color.blue / 255.0f,
                             st.color.alpha / 255.0f};
        float p = st.position.number;
        if (st.position.unit == Rml::Unit::PX && lenOrAng > 0.0f)
            p /= lenOrAng;
        else if (st.position.unit == Rml::Unit::PERCENT)
            p *= 0.01f;
        s->base.positions[i >> 2][i & 3] = p;
    }
    s->base.params = {rep ? 1.0f : 0.0f, float(std::max<size_t>(1, n)), lenOrAng, 0.0f};
    const auto hnd = static_cast<Rml::CompiledShaderHandle>(impl_->nextShader++);
    impl_->shaders.emplace(hnd, std::move(s));
    return hnd;
}
void WgpuRenderer::RenderShader(Rml::CompiledShaderHandle sh, Rml::CompiledGeometryHandle g, Rml::Vector2f tr,
                                Rml::TextureHandle) {
    if (!sh || !g) return;
    const auto& lc = impl_->layerStack.back();
    pushScopedCmd(*impl_, CmdKind::DrawShader, g, sh, tr,
                  lc.clipEnabled ? StencilMode::TestEqual : StencilMode::Disabled, lc.clipRef);
}

void WgpuRenderer::renderFrame(WGPUTextureView target, Wgpu::TextureFormat colorFormat, uint32_t width, uint32_t height,
                               Rml::Context& context, std::array<float, 4> clearColor) {
    if (!target || !width || !height) return;
    impl_->commands.clear();
    impl_->layerStack = {{0, false, 1}};
    impl_->nextLayer = 1;
    impl_->scissorEnabled = impl_->hasTransform = false;
    context.Render();

    FrameState fs{target, colorFormat, width, height, 0, 0, clearColor, false};
    fs.layerCleared.assign(impl_->nextLayer, false);
    const glm::mat4 proj = orthoProjection(width, height);
    size_t estFilter = 4;
    for (const auto& cmd : impl_->commands) {
        if (cmd.kind == CmdKind::Draw || cmd.kind == CmdKind::StencilDraw)
            fs.draws.push_back({proj * cmd.transform, {cmd.translation.x, cmd.translation.y}});
        else if (cmd.kind == CmdKind::DrawShader) {
            if (const auto it = impl_->shaders.find(cmd.texture); it != impl_->shaders.end()) {
                auto gu = it->second->base;
                gu.transform = proj * cmd.transform;
                gu.translation = {cmd.translation.x, cmd.translation.y};
                fs.grads.push_back(gu);
            }
        } else if (cmd.kind == CmdKind::Composite) {
            fs.usesLayer0Tex |= (cmd.srcLayer == 0);
            estFilter += 4 + cmd.filters.size() * 4;
        } else
            fs.usesLayer0Tex |= ((cmd.kind == CmdKind::SaveTex || cmd.kind == CmdKind::SaveMask) && cmd.srcLayer == 0);
    }
    ensureLayers(*impl_, impl_->nextLayer, colorFormat, width, height, fs.usesLayer0Tex);
    ensurePool(*impl_, impl_->drawUniforms, std::max<size_t>(1, fs.draws.size()), "rgui/uniforms");
    ensurePool(*impl_, impl_->gradUniforms, std::max<size_t>(1, fs.grads.size()), "rgui/grad-u");
    ensurePool(*impl_, impl_->filterUniforms, estFilter, "rgui/filter-u");
    Wgpu::CommandList cmds{impl_->device};
    fs.cmds = &cmds;
    execFrame(*impl_, fs);
    writePool(impl_->device, impl_->drawUniforms, fs.draws);
    writePool(impl_->device, impl_->gradUniforms, fs.grads);
    writePool(impl_->device, impl_->filterUniforms, fs.filters);
    cmds.submit();
    flushRetired(*impl_);
}

void WgpuRenderer::captureToFile(Rml::Context& context, const std::filesystem::path& path, CaptureRect rect,
                                 std::array<float, 4> clearColor) {
    const std::string ext = toLower(path.extension().string());
    if (path.empty() || (ext != ".png" && ext != ".jpg" && ext != ".jpeg" && ext != ".bmp" && ext != ".tga"))
        throw Lattice::Exception<WgpuRenderer>("invalid screenshot path '{}'", path.string());
    const auto dims = context.GetDimensions();
    if (dims.x <= 0 || dims.y <= 0) throw Lattice::Exception<WgpuRenderer>("context has invalid dimensions");
    const int x0 = std::clamp(rect.width > 0 ? rect.x : 0, 0, dims.x - 1),
              y0 = std::clamp(rect.height > 0 ? rect.y : 0, 0, dims.y - 1);
    const int rw = std::clamp(rect.width > 0 ? rect.width : dims.x, 1, dims.x - x0),
              rh = std::clamp(rect.height > 0 ? rect.height : dims.y, 1, dims.y - y0);
    Wgpu::Texture target(impl_->device,
                         {uint32_t(dims.x), uint32_t(dims.y), 1, 1, Wgpu::TextureFormat::RGBA8Unorm,
                          Wgpu::TextureUsage::RenderAttachment | Wgpu::TextureUsage::CopySource, "rgui/cap"});
    renderFrame(target.view(), Wgpu::TextureFormat::RGBA8Unorm, uint32_t(dims.x), uint32_t(dims.y), context,
                clearColor);
    const uint32_t bpr = ((uint32_t(rw) * 4 + 255) / 256) * 256;
    Wgpu::Buffer readback(
        impl_->device,
        {size_t(bpr) * size_t(rh), Wgpu::BufferUsage::CopyDestination | Wgpu::BufferUsage::CopySource, "rgui/rb"});
    Wgpu::CommandList copy(impl_->device);
    WGPUTexelCopyTextureInfo src{
        .texture = target.native(), .origin = {uint32_t(x0), uint32_t(y0), 0}, .aspect = WGPUTextureAspect_All};
    WGPUTexelCopyBufferInfo dst{.layout = {.bytesPerRow = bpr, .rowsPerImage = uint32_t(rh)},
                                .buffer = readback.native()};
    WGPUExtent3D extent{uint32_t(rw), uint32_t(rh), 1};
    wgpuCommandEncoderCopyTextureToBuffer(copy.encoder(), &src, &dst, &extent);
    copy.submit();
    std::vector<std::byte> staged(size_t(bpr) * size_t(rh));
    impl_->device.readBuffer(readback, 0, staged);
    auto* px = reinterpret_cast<uint8_t*>(staged.data());
    for (int y = 0; y < rh; ++y) {
        const auto* sr = px + size_t(y) * bpr;
        uint8_t* dr = px + size_t(y) * rw * 4;
        for (int x = 0; x < rw; ++x, sr += 4, dr += 4)
            for (int c = 0; c < 4; ++c)
                dr[c] = (c < 3 && sr[3] > 0 && sr[3] < 255) ? uint8_t(std::min(255, int(sr[c]) * 255 / sr[3])) : sr[c];
    }
    if (const auto parent = path.parent_path(); !parent.empty()) std::filesystem::create_directories(parent);
    if (!writeImage(path, ext, uint32_t(rw), uint32_t(rh), px))
        throw Lattice::Exception<WgpuRenderer>("failed to write screenshot '{}'", path.string());
}

} // namespace Rgui
