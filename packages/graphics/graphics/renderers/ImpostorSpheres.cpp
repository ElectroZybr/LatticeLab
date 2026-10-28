#include "ImpostorSpheres.hpp"

#include <array>
#include <filesystem>
#include <optional>
#include <span>

#include <transferwgpu/Storage.hpp>
#include <wgpu/ShaderFile.hpp>

namespace {

constexpr auto Both = Wgpu::ShaderStage::Vertex | Wgpu::ShaderStage::Fragment;

// Group 1: the elements (0), the look (1), the table (2) — Attributes.wgsl and spheres3d.wgsl.
constexpr std::array<Wgpu::LayoutEntry, 3> groupEntries{{
    {.binding = 0, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Vertex},
    {.binding = 1, .type = Wgpu::BindingType::Uniform, .visibility = Both},
    {.binding = 2, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Vertex},
}};

/// Rows of a block of `columns` columns of `bytes` bytes, rounded up to four.
size_t blockRows(uint64_t bytes, size_t columns) {
    const uint64_t words = bytes / 4, header = 4 + 4 * columns;
    return columns && words > header ? size_t((words - header) / columns) : 0;
}

}

struct ImpostorSpheres::Program {
    Program(RenderLayout& layout, const std::filesystem::path& path)
        : group(layout.device(), groupEntries, "spheres"),
          noTable(layout.device(), {.size = 32, .usage = Wgpu::BufferUsage::Storage, .label = "spheres/no-table"}),
          shader(layout.device(),
                 {.source = layout.lighting()->source() +
                            Wgpu::readShader(std::filesystem::path(GRAPHICS_SHADERS) / "Attributes.wgsl") +
                            Wgpu::readShader(path),
                  .label = "spheres"}),
          pipeline(layout.device(), shader,
                   {.colorFormat = layout.colorFormat(),
                    .depthFormat = layout.depthFormat(),
                    .layouts = {&layout.camera(), &group},
                    .label = "spheres"}),
          lighting(layout.lightingVersion()) {}
    Wgpu::BindingLayout group;
    Wgpu::Buffer noTable; // an empty block: zero rows
    Wgpu::Shader shader;
    RenderPipeline pipeline;
    uint64_t lighting;
};

/// Group 1 over one version of the elements and the table, with the look of the object.
struct ImpostorSpheres::Group final : SphereRenderer::Binding {
    Group(Wgpu::Device& device, Program& program, const Wgpu::Buffer& elements, const Wgpu::Buffer& table)
        : look(device, {.size = sizeof(SphereLook),
                        .usage = Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination,
                        .label = "spheres/look"}),
          set(device, program.group,
              std::array{Wgpu::Binding{.binding = 0, .buffer = &elements}, Wgpu::Binding{.binding = 1, .buffer = &look},
                         Wgpu::Binding{.binding = 2, .buffer = &table}}) {}
    Wgpu::Buffer look;
    Wgpu::BindingSet set;
    Transfer::Stamp elements;
    std::optional<Transfer::Stamp> table;
    uint64_t lighting = 0;
};

ImpostorSpheres::ImpostorSpheres(RenderLayout& layout, const std::filesystem::path& shader)
    : layout_(layout), shader_(shader.empty() ? std::filesystem::path(GRAPHICS_SHADERS) / "spheres3d.wgsl" : shader) {}

ImpostorSpheres::~ImpostorSpheres() = default;

ImpostorSpheres::Program& ImpostorSpheres::program() {
    if (!program_ || program_->lighting != layout_.lightingVersion()) {
        program_.reset();
        program_ = std::make_unique<Program>(layout_, shader_);
    }
    return *program_;
}

size_t ImpostorSpheres::draw(RenderPass& pass, const ViewState& view, const SphereData& data,
                             std::unique_ptr<Binding>& binding) {
    const auto elements = data.elements.latest();
    const auto table = data.table ? data.table->latest() : nullptr;
    if (!elements || (data.table && !table) || !layout_.lighting()) return 0;
    // The elements' schema is fixed; the size of a version gives its rows.
    const size_t rows = blockRows(elements->storage().layout().bytes, data.columns);
    if (!rows) return 0;

    auto& program = this->program();
    auto* group = static_cast<Group*>(binding.get());
    const std::optional<Transfer::Stamp> tableStamp = table ? std::optional(table->stamp()) : std::nullopt;
    if (!group || group->elements != elements->stamp() || group->table != tableStamp ||
        group->lighting != program.lighting) {
        auto fresh = std::make_unique<Group>(layout_.device(), program, Transfer::Wgpu::buffer(*elements),
                                             table ? Transfer::Wgpu::buffer(*table) : program.noTable);
        fresh->elements = elements->stamp();
        fresh->table = tableStamp;
        fresh->lighting = program.lighting;
        binding = std::move(fresh);
        group = static_cast<Group*>(binding.get());
    }
    layout_.device().writeBuffer(group->look, 0, std::as_bytes(std::span(&data.look, 1)));
    pass.keepAlive(elements);
    if (table) pass.keepAlive(table);
    pass.setPipeline(program.pipeline);
    pass.setBindings(0, view.cameraGroup);
    pass.setBindings(1, group->set);
    pass.draw(6, uint32_t(rows));
    return rows;
}
