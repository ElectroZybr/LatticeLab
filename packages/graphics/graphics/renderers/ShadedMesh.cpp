#include "ShadedMesh.hpp"

#include <array>
#include <cmath>
#include <filesystem>
#include <span>

#include <glm/matrix.hpp>
#include <glm/trigonometric.hpp>
#include <wgpu/ShaderFile.hpp>

namespace {

struct Uniform {
    glm::mat4 model;
    glm::mat4 normalMatrix;
    glm::vec4 color;
    glm::vec4 fill;
    glm::vec4 wire;
    glm::vec4 edge;
    glm::vec4 hidden;
    glm::vec4 material;
};

static_assert(sizeof(Uniform) == 224);

constexpr std::array<Wgpu::LayoutEntry, 4> groupEntries{{
    {.binding = 0, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Vertex},
    {.binding = 1, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Vertex},
    {.binding = 2, .type = Wgpu::BindingType::Uniform},
    {.binding = 3, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Vertex},
}};

}

/// One object's data on the pipeline: its uniform and the group over the mesh buffers.
struct ShadedMesh::Group final : MeshRenderer::Binding {
    Group(Wgpu::Device& device, Wgpu::BindingLayout& layout, Wgpu::Buffer& noEdges, GpuMesh& mesh)
        : uniform(device, {.size = sizeof(Uniform),
                           .usage = Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination,
                           .label = "mesh/object"}),
          set(device, layout,
              std::array{
                  Wgpu::Binding{.binding = 0, .buffer = mesh.vertices()},
                  Wgpu::Binding{.binding = 1, .buffer = mesh.indices()},
                  Wgpu::Binding{.binding = 2, .buffer = &uniform},
                  Wgpu::Binding{.binding = 3, .buffer = mesh.edges() ? mesh.edges() : &noEdges},
              }),
          generation(mesh.generation()) {}
    Wgpu::Buffer uniform;
    Wgpu::BindingSet set;
    uint64_t generation;
};

/// What every variant shares: the object group, a stand-in for meshes without edges and
/// the shader.
struct ShadedMesh::Program {
    Program(Wgpu::Device& device, const std::filesystem::path& path)
        : group(device, groupEntries, "mesh"),
          noEdges(device, {.size = sizeof(MeshEdge), .usage = Wgpu::BufferUsage::Storage, .label = "mesh/no-edges"}),
          shader(device, {.source = Wgpu::readShader(path), .label = "mesh"}) {}
    Wgpu::BindingLayout group;
    Wgpu::Buffer noEdges;
    Wgpu::Shader shader;
};

ShadedMesh::ShadedMesh(RenderLayout& layout, const std::filesystem::path& shader)
    : layout_(layout), device_(layout.device()),
      shader_(shader.empty() ? std::filesystem::path(GRAPHICS_SHADERS) / "Mesh.wgsl" : shader) {}

ShadedMesh::~ShadedMesh() = default;

ShadedMesh::Program& ShadedMesh::program() {
    if (!program_) program_ = std::make_unique<Program>(device_, shader_);
    return *program_;
}

RenderPipeline& ShadedMesh::faces(bool blend, bool cullBack) {
    auto& pipeline = faces_[(blend ? 2 : 0) + (cullBack ? 1 : 0)];
    if (!pipeline)
        pipeline =
            std::make_unique<RenderPipeline>(device_, program().shader,
                                             RenderPipelineDesc{.colorFormat = layout_.colorFormat(),
                                                                .depthFormat = layout_.depthFormat(),
                                                                .depthWrite = !blend,
                                                                .blend = blend,
                                                                .cull = cullBack ? CullMode::Back : CullMode::None,
                                                                .layouts = {&layout_.camera(), &program().group},
                                                                .label = blend ? "mesh/transparent" : "mesh"});
    return *pipeline;
}

RenderPipeline& ShadedMesh::lines(Lines kind) {
    auto& pipeline = lines_[size_t(kind)];
    if (!pipeline) {
        const bool hidden = kind == Lines::Hidden;
        pipeline = std::make_unique<RenderPipeline>(
            device_, program().shader,
            RenderPipelineDesc{.colorFormat = layout_.colorFormat(),
                               .depthFormat = layout_.depthFormat(),
                               .depthWrite = false,
                               .depthCompare = hidden                  ? DepthCompare::Greater
                                               : kind == Lines::Always ? DepthCompare::Always
                                                                       : DepthCompare::LessEqual,
                               .blend = true,
                               .layouts = {&layout_.camera(), &program().group},
                               .vertexEntry = hidden ? "vsHidden" : "vsEdge",
                               .fragmentEntry = hidden ? "fsHidden" : "fsEdge",
                               .label = hidden ? "mesh/hidden-lines" : "mesh/lines"});
    }
    return *pipeline;
}

void ShadedMesh::draw(RenderPass& pass, const ViewState& view, GpuMesh& mesh, const MeshStyle& style,
                      const glm::mat4& model, std::unique_ptr<Binding>& binding) {
    if (!mesh.indexCount()) return;
    auto* group = static_cast<Group*>(binding.get());
    if (!group || mesh.generation() != group->generation) {
        binding.reset();
        binding = std::make_unique<Group>(device_, program().group, program().noEdges, mesh);
        group = static_cast<Group*>(binding.get());
    }

    using Mode = MeshStyle::Mode;
    const Mode m = style.mode();
    const bool lit = m == Mode::Shaded || m == Mode::ShadedEdges;
    const Uniform uniform{
        .model = model,
        .normalMatrix = glm::transpose(glm::inverse(model)),
        .color = glm::vec4(style.color, lit ? style.opacity : 1.0f),
        .fill = glm::vec4(style.fillColor, lit ? 1.0f : 0.0f),
        .wire = glm::vec4(style.triangleColor, style.triangles ? style.triangleWidth : 0.0f),
        .edge = glm::vec4(style.edgeColor, style.edgeWidth),
        .hidden = glm::vec4(style.hiddenColor, style.hiddenWidth),
        .material =
            glm::vec4(style.specular, style.shininess, std::cos(glm::radians(style.creaseAngle)), style.dashLength),
    };
    device_.writeBuffer(group->uniform, 0, std::as_bytes(std::span(&uniform, 1)));
    pass.setBindings(0, view.cameraGroup);
    pass.setBindings(1, group->set);

    if (m != Mode::Wireframe) {
        pass.setPipeline(faces(lit && style.opacity < 1.0f, style.cullBack));
        pass.draw(mesh.indexCount());
    }
    const uint32_t lineVertices = mesh.edgeCount() * 6;
    if (m == Mode::Shaded || !lineVertices) return;
    if (m == Mode::HiddenVisible) {
        pass.setPipeline(lines(Lines::Hidden));
        pass.draw(lineVertices);
    }
    pass.setPipeline(lines(m == Mode::Wireframe ? Lines::Always : Lines::Visible));
    pass.draw(lineVertices);
}
