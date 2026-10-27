#include "ImpostorSpheres.hpp"

#include <array>
#include <optional>
#include <span>

#include <Lattice/tools/Exception.hpp>
#include <transferwgpu/Storage.hpp>
#include <wgpu/ShaderFile.hpp>

namespace {

using Error = Lattice::Exception<ImpostorSpheres>;

// Mirrors `Params` in spheres3d.wgsl.
struct Params {
    uint32_t rows;
    uint32_t hasKinds;
    uint32_t paletteSize;
    uint32_t pad;
};

static_assert(sizeof(Params) == 16);

constexpr std::array<Wgpu::LayoutEntry, 4> groupEntries{{
    {.binding = 0, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Vertex},
    {.binding = 1, .type = Wgpu::BindingType::Uniform, .visibility = Wgpu::ShaderStage::Vertex},
    {.binding = 2, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Vertex},
    {.binding = 3, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Vertex},
}};

}

struct ImpostorSpheres::Program {
    Program(RenderLayout& layout, const std::filesystem::path& path)
        : group(layout.device(), groupEntries, "spheres"),
          noKinds(layout.device(), {.size = 4, .usage = Wgpu::BufferUsage::Storage, .label = "spheres/no-kinds"}),
          shader(layout.device(), {.source = Wgpu::readShader(path), .label = "spheres"}),
          pipeline(layout.device(), shader,
                   {.colorFormat = layout.colorFormat(),
                    .depthFormat = layout.depthFormat(),
                    .layouts = {&layout.camera(), &group},
                    .label = "spheres"}) {}
    Wgpu::BindingLayout group;
    Wgpu::Buffer noKinds;
    Wgpu::Shader shader;
    RenderPipeline pipeline;
};

/// Group 1 over one version of each input; immutable, so a draw encoded earlier keeps
/// its own parameters even when a later draw rebinds before submission.
struct ImpostorSpheres::Group final : SphereRenderer::Binding {
    Group(Wgpu::Device& device, Program& program, const Wgpu::Buffer& positions, const Wgpu::Buffer& palette,
          const Wgpu::Buffer& kinds, const Params& value)
        : params(device, {.size = sizeof(Params),
                          .usage = Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination,
                          .label = "spheres/params"}),
          set(device, program.group,
              std::array{
                  Wgpu::Binding{.binding = 0, .buffer = &positions}, Wgpu::Binding{.binding = 1, .buffer = &params},
                  Wgpu::Binding{.binding = 2, .buffer = &palette}, Wgpu::Binding{.binding = 3, .buffer = &kinds}}) {
        device.writeBuffer(params, 0, std::as_bytes(std::span(&value, 1)));
    }
    Wgpu::Buffer params;
    Wgpu::BindingSet set;
    Transfer::Stamp positions, palette;
    std::optional<Transfer::Stamp> kinds;
};

ImpostorSpheres::ImpostorSpheres(RenderLayout& layout, const std::filesystem::path& shader)
    : layout_(layout), shader_(shader.empty() ? std::filesystem::path(GRAPHICS_SHADERS) / "spheres3d.wgsl" : shader) {}

ImpostorSpheres::~ImpostorSpheres() = default;

ImpostorSpheres::Program& ImpostorSpheres::program() {
    if (!program_) program_ = std::make_unique<Program>(layout_, shader_);
    return *program_;
}

size_t ImpostorSpheres::draw(RenderPass& pass, const ViewState& view, const SphereData& data,
                             std::unique_ptr<Binding>& binding) {
    const auto positions = data.positions.latest();
    const auto palette = data.palette.latest();
    if (!positions || !palette) return 0;
    const auto rows = positions->storage().layout().bytes / (3 * sizeof(float));
    const auto paletteSize = palette->storage().layout().bytes / sizeof(glm::vec4);
    if (!rows || !paletteSize) return 0;
    if (rows > UINT32_MAX || paletteSize > UINT32_MAX) throw Error("{} spheres, {} palette records", rows, paletteSize);
    // Kinds of another step than the centers are left out until they match.
    auto kinds = data.kinds ? data.kinds->latest() : nullptr;
    if (kinds && kinds->storage().layout().bytes != rows * sizeof(uint32_t)) kinds.reset();

    auto& program = this->program();
    auto* group = static_cast<Group*>(binding.get());
    const std::optional<Transfer::Stamp> kindsStamp = kinds ? std::optional(kinds->stamp()) : std::nullopt;
    if (!group || group->positions != positions->stamp() || group->palette != palette->stamp() ||
        group->kinds != kindsStamp) {
        const Params params{
            .rows = uint32_t(rows), .hasKinds = kinds ? 1u : 0u, .paletteSize = uint32_t(paletteSize), .pad = 0};
        auto fresh = std::make_unique<Group>(layout_.device(), program, Transfer::Wgpu::buffer(*positions),
                                             Transfer::Wgpu::buffer(*palette),
                                             kinds ? Transfer::Wgpu::buffer(*kinds) : program.noKinds, params);
        fresh->positions = positions->stamp();
        fresh->palette = palette->stamp();
        fresh->kinds = kindsStamp;
        binding = std::move(fresh);
        group = static_cast<Group*>(binding.get());
    }
    pass.keepAlive(positions);
    pass.keepAlive(palette);
    if (kinds) pass.keepAlive(kinds);
    pass.setPipeline(program.pipeline);
    pass.setBindings(0, view.cameraGroup);
    pass.setBindings(1, group->set);
    pass.draw(6, uint32_t(rows));
    return rows;
}
