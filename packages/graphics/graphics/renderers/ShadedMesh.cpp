#include "ShadedMesh.hpp"

#include <array>
#include <cmath>
#include <filesystem>
#include <span>

#include <glm/matrix.hpp>
#include <glm/trigonometric.hpp>
#include <wgpu/ShaderFile.hpp>

namespace {

// Mirrors `Object` in Mesh.wgsl.
struct Uniform {
    glm::mat4 model;
    glm::mat4 normalMatrix;
    Material material;
    glm::vec4 fill;
    glm::vec4 wire;
    glm::vec4 edge;
    glm::vec4 lines; // cos of the crease angle, dash length, visible/hidden mask, dashed hidden lines
};

static_assert(sizeof(Uniform) == 240);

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
    uint64_t lighting = 0;
};

/// The mesh shader; its edge kinds mirror MeshEdge::Kind.
std::string meshShader(const std::filesystem::path& path) {
    auto text = Wgpu::readShader(path);
    Wgpu::requireShaderConstant(text, "EDGE_MESH", uint32_t(MeshEdge::Mesh), "mesh");
    return text;
}

/// What every variant shares: the object group, a stand-in for meshes without edges and
/// the shader on the window's lighting model.
struct ShadedMesh::Program {
    Program(Wgpu::Device& device, const std::filesystem::path& path, const LightingModel& lighting, uint64_t version)
        : group(device, groupEntries, "mesh"),
          noEdges(device, {.size = sizeof(MeshEdge), .usage = Wgpu::BufferUsage::Storage, .label = "mesh/no-edges"}),
          shader(device, {.source = lighting.source() + meshShader(path), .label = "mesh"}), lighting(version) {}
    Wgpu::BindingLayout group;
    Wgpu::Buffer noEdges;
    Wgpu::Shader shader;
    uint64_t lighting;
};

ShadedMesh::ShadedMesh(RenderLayout& layout, const std::filesystem::path& shader)
    : layout_(layout), device_(layout.device()),
      shader_(shader.empty() ? std::filesystem::path(GRAPHICS_SHADERS) / "Mesh.wgsl" : shader) {}

ShadedMesh::~ShadedMesh() = default;

ShadedMesh::Program& ShadedMesh::program() {
    if (!program_ || program_->lighting != layout_.lightingVersion()) {
        faces_ = {};
        lines_ = {};
        program_.reset();
        program_ = std::make_unique<Program>(device_, shader_, *layout_.lighting(), layout_.lightingVersion());
    }
    return *program_;
}

RenderPipeline& ShadedMesh::faces(Faces kind, bool cullBack) {
    auto& pipeline = faces_[size_t(kind) * 2 + (cullBack ? 1 : 0)];
    if (!pipeline) {
        static constexpr std::array labels{"mesh", "mesh/transparent", "mesh/depth", "mesh/xray", "mesh/triangles"};
        pipeline = std::make_unique<RenderPipeline>(
            device_, program().shader,
            RenderPipelineDesc{.colorFormat = layout_.colorFormat(),
                               .depthFormat = layout_.depthFormat(),
                               .depthWrite = kind == Faces::Opaque || kind == Faces::Depth,
                               .depthCompare = kind == Faces::Xray ? DepthCompare::LessEqual : DepthCompare::Less,
                               .blend = kind != Faces::Opaque && kind != Faces::Depth,
                               .colorWrite = kind != Faces::Depth,
                               .cull = cullBack ? CullMode::Back : CullMode::None,
                               .layouts = {&layout_.camera(), &program().group},
                               .fragmentEntry = kind == Faces::Depth ? "fsDepth" : "fs",
                               .label = labels[size_t(kind)]});
    }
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
                               .depthCompare = kind == Lines::All ? DepthCompare::Always
                                               : hidden           ? DepthCompare::Greater
                                                                  : DepthCompare::LessEqual,
                               .blend = true,
                               .layouts = {&layout_.camera(), &program().group},
                               .vertexEntry = hidden ? "vsHidden" : "vsEdge",
                               .fragmentEntry = hidden ? "fsHidden" : "fsEdge",
                               .label = kind == Lines::All ? "mesh/all-lines"
                                        : hidden           ? "mesh/hidden-lines"
                                                           : "mesh/lines"});
    }
    return *pipeline;
}

void ShadedMesh::draw(RenderPass& pass, const ViewState& view, GpuMesh& mesh, const Material& material,
                      const MeshStyle& style, const glm::mat4& model, std::unique_ptr<Binding>& binding) {
    if (!mesh.indexCount() || !layout_.lighting()) return;
    auto& program = this->program();
    auto* group = static_cast<Group*>(binding.get());
    if (!group || mesh.generation() != group->generation || group->lighting != program.lighting) {
        binding.reset();
        binding = std::make_unique<Group>(device_, program.group, program.noEdges, mesh);
        group = static_cast<Group*>(binding.get());
        group->lighting = program.lighting;
    }

    // No surface: only the triangles are drawn. X-ray keeps the depth of its nearest surface: one layer blends over
    // the scene and its own hidden lines stay hidden.
    const bool filled = style.filled();
    Material surface = material;
    surface.color = style.fillColor;
    surface.opacity = style.opacity(material.opacity);
    const uint32_t parts = style.lineMask();
    const Uniform uniform{
        .model = model,
        .normalMatrix = glm::transpose(glm::inverse(model)),
        .material = surface,
        .fill = glm::vec4(style.fillColor, !filled ? -1.0f : (style.lit() ? 1.0f : 0.0f)),
        .wire = glm::vec4(style.triangleColor, style.triangles ? style.triangleWidth : 0.0f),
        .edge = glm::vec4(style.edgeColor, style.edgeWidth),
        .lines = glm::vec4(std::cos(glm::radians(style.creaseAngle)), style.dashLength, float(parts),
                           style.edgeMode == "hidden-dashed" ? 1.0f : 0.0f),
    };
    device_.writeBuffer(group->uniform, 0, std::as_bytes(std::span(&uniform, 1)));
    pass.setBindings(0, view.cameraGroup);
    pass.setBindings(1, group->set);

    const uint32_t lineVertices = mesh.edgeCount() * 6;
    const bool drawLines = parts && lineVertices;
    if (!filled) {
        // The triangles over the scene; the depth of the unseen surface still tells visible lines from hidden ones.
        if (style.triangles) {
            pass.setPipeline(faces(Faces::Lines, false));
            pass.draw(mesh.indexCount());
        }
        if (drawLines && style.edgeMode != "hidden-solid") {
            pass.setPipeline(faces(Faces::Depth, style.cullBack));
            pass.draw(mesh.indexCount());
        }
    } else {
        const Faces kind = style.xray ? Faces::Xray : surface.opacity < 1.0f ? Faces::Transparent : Faces::Opaque;
        if (kind == Faces::Xray) {
            pass.setPipeline(faces(Faces::Depth, style.cullBack));
            pass.draw(mesh.indexCount());
        }
        pass.setPipeline(faces(kind, style.cullBack));
        pass.draw(mesh.indexCount());
    }
    if (!drawLines) return;
    if (style.edgeMode == "hidden-solid") {
        pass.setPipeline(lines(Lines::All));
        pass.draw(lineVertices);
        return;
    }
    if (parts & 2u) {
        pass.setPipeline(lines(Lines::Hidden));
        pass.draw(lineVertices);
    }
    if (parts & 1u) {
        pass.setPipeline(lines(Lines::Visible));
        pass.draw(lineVertices);
    }
}
