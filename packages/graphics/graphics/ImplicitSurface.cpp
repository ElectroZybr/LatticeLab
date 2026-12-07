#include "ImplicitSurface.hpp"

#include <array>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <span>
#include <string>

#include <boundarieswgpu/Codegen.hpp>
#include <boundarieswgpu/GeometrySource.hpp>
#include <lattice-tools/Exception.hpp>
#include <wgpu/CommandList.hpp>
#include <wgpu/ComputePass.hpp>
#include <wgpu/ShaderFile.hpp>

namespace {

using Error = Lattice::Exception<ImplicitSurface>;

struct Params {
    glm::vec4 origin;
    glm::uvec4 bricks;
    glm::uvec4 capacity;
};

struct Counters { uint32_t slots, vertices, indices; };

constexpr uint32_t BrickCells = ImplicitSurface::Brick * ImplicitSurface::Brick * ImplicitSurface::Brick;
constexpr uint32_t BrickCorners =
    (ImplicitSurface::Brick + 1) * (ImplicitSurface::Brick + 1) * (ImplicitSurface::Brick + 1);
constexpr uint32_t SlotWords = BrickCorners + BrickCells;

/// The kernel text; its constants mirror the C++ code and are checked when it is read.
std::string kernelSource() {
    auto text = Wgpu::readShader(std::filesystem::path(GRAPHICS_SHADERS) / "ImplicitSurface.wgsl");
    Wgpu::requireShaderConstant(text, "BRICK", ImplicitSurface::Brick, "implicit-surface");
    Wgpu::requireShaderConstant(text, "SLOT_WORDS", SlotWords, "implicit-surface");
    return text;
}

constexpr std::array<Wgpu::LayoutEntry, 8> Entries{{
    {.binding = 0, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 1, .type = Wgpu::BindingType::Uniform, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 2, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 3, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 4, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 5, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 6, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 7, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
}};

std::unique_ptr<Wgpu::Buffer> storage(Wgpu::Device& device, uint64_t bytes, const char* label) {
    return std::make_unique<Wgpu::Buffer>(
        device,
        Wgpu::BufferDesc{.size = std::max<uint64_t>(bytes, 4), .usage = Wgpu::BufferUsage::Storage, .label = label});
}

}

struct ImplicitSurface::Pipelines {
    Pipelines(Wgpu::Device& device, Wgpu::BindingLayout& layout, const Boundaries::Program& program)
        : shader(device, {.source = Boundaries::Wgpu::geometrySource() +
                                    Boundaries::Wgpu::generateDistance(program, "sdfDistance") + kernelSource(),
                          .label = "implicit-surface"}),
          clear(device, shader, {.layouts = {&layout}, .entry = "clear", .label = "implicit-surface/clear"}),
          classify(device, shader, {.layouts = {&layout}, .entry = "classify", .label = "implicit-surface/classify"}),
          sample(device, shader, {.layouts = {&layout}, .entry = "sample", .label = "implicit-surface/sample"}),
          place(device, shader, {.layouts = {&layout}, .entry = "place", .label = "implicit-surface/place"}),
          connect(device, shader, {.layouts = {&layout}, .entry = "connect", .label = "implicit-surface/connect"}) {}

    Wgpu::Shader shader;
    Wgpu::ComputePipeline clear, classify, sample, place, connect;
};

ImplicitSurface::ImplicitSurface(Wgpu::Device& device, GpuMesh& mesh)
    : mesh_(mesh), device_(device), layout_(device, Entries, "implicit-surface"),
      params_(device, {.size = sizeof(Params),
                       .usage = Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination,
                       .label = "implicit-surface/params"}),
      counters_(device, {.size = sizeof(Counters),
                         .usage = Wgpu::BufferUsage::Storage | Wgpu::BufferUsage::CopyDestination |
                                  Wgpu::BufferUsage::CopySource,
                         .label = "implicit-surface/counters"}) {}

ImplicitSurface::~ImplicitSurface() = default;

void ImplicitSurface::prepare(const Boundaries::Wgpu::GpuGeometry& geometry, const Boundaries::Space& space,
                              uint32_t resolution) {
    if (!resolution) throw Error("resolution must be positive");
    const glm::vec3 size = space.size();
    const float cell = std::max({size.x, size.y, size.z}) / float(resolution);
    const glm::uvec3 bricks = glm::max(glm::uvec3(glm::ceil(size / (cell * float(Brick)))), glm::uvec3(1u));
    origin_ = space.origin();
    cell_ = cell;
    if (bricks != bricks_) {
        bricks_ = bricks;
        const uint64_t total = uint64_t(bricks.x) * bricks.y * bricks.z;
        slotOf_ = storage(device_, total * 4, "implicit-surface/slot-of");
        // A first guess from the area of the box in bricks; run() grows what overflows.
        const uint64_t area =
            2ull * (uint64_t(bricks.x) * bricks.y + uint64_t(bricks.y) * bricks.z + uint64_t(bricks.z) * bricks.x);
        capacity_ = {uint32_t(std::min(total, area * 2)), 0, 0};
        capacity_[1] = capacity_[0] * 128;
        capacity_[2] = capacity_[1] * 7;
        brickOf_.reset();
    }
    const auto structure = Boundaries::Wgpu::structure(geometry.program());
    if (!pipelines_ || structure != structure_) {
        structure_ = structure;
        pipelines_.reset();
        pipelines_ = std::make_unique<Pipelines>(device_, layout_, geometry.program());
    }
}

void ImplicitSurface::bind(const Boundaries::Wgpu::GpuGeometry& geometry) {
    if (!brickOf_ || brickOf_->size() < uint64_t(capacity_[0]) * 4) {
        brickOf_ = storage(device_, uint64_t(capacity_[0]) * 4, "implicit-surface/brick-of");
        slotData_ = storage(device_, uint64_t(capacity_[0]) * SlotWords * 4, "implicit-surface/slot-data");
    }
    mesh_.reserve(uint64_t(capacity_[1]) * sizeof(MeshVertex), uint64_t(capacity_[2]) * sizeof(uint32_t));

    const std::array bindings{
        Wgpu::Binding{.binding = 0, .buffer = &geometry.code()}, Wgpu::Binding{.binding = 1, .buffer = &params_},
        Wgpu::Binding{.binding = 2, .buffer = &counters_},       Wgpu::Binding{.binding = 3, .buffer = slotOf_.get()},
        Wgpu::Binding{.binding = 4, .buffer = brickOf_.get()},   Wgpu::Binding{.binding = 5, .buffer = slotData_.get()},
        Wgpu::Binding{.binding = 6, .buffer = mesh_.vertices()}, Wgpu::Binding{.binding = 7, .buffer = mesh_.indices()},
    };
    set_.reset();
    set_ = std::make_unique<Wgpu::BindingSet>(device_, layout_, bindings);
}

void ImplicitSurface::dispatch() {
    const uint64_t total = uint64_t(bricks_.x) * bricks_.y * bricks_.z;
    Wgpu::CommandList commands{device_};
    {
        Wgpu::ComputePass pass{commands, "implicit-surface"};
        pass.setBindings(0, *set_);
        pass.setPipeline(pipelines_->clear);
        pass.dispatchCovering(total, 64);
        pass.setPipeline(pipelines_->classify);
        pass.dispatchCovering(total, 64);
        for (auto* stage : {&pipelines_->sample, &pipelines_->place, &pipelines_->connect}) {
            pass.setPipeline(*stage);
            pass.dispatchCovering(uint64_t(capacity_[0]) * 64, 64);
        }
    }
    commands.submit();
}

bool ImplicitSurface::run(const Boundaries::Wgpu::GpuGeometry& geometry) {
    bind(geometry);
    const uint64_t total = uint64_t(bricks_.x) * bricks_.y * bricks_.z;
    const Params params{.origin = glm::vec4(origin_, cell_),
                        .bricks = glm::uvec4(bricks_, uint32_t(total)),
                        .capacity = glm::uvec4(capacity_[0], capacity_[1], capacity_[2], 0)};
    device_.writeBuffer(params_, 0, std::as_bytes(std::span(&params, 1)));
    const Counters zero{};
    device_.writeBuffer(counters_, 0, std::as_bytes(std::span(&zero, 1)));
    dispatch();
    Counters counts{};
    device_.readBuffer(counters_, 0, std::as_writable_bytes(std::span(&counts, 1)));
    const std::array<uint32_t, 3> needed{counts.slots, counts.vertices, counts.indices};
    bool fits = true;
    for (size_t i = 0; i < 3; ++i)
        if (needed[i] > capacity_[i]) {
            capacity_[i] = needed[i] + needed[i] / 4;
            fits = false;
        }
    mesh_.setIndexCount(fits ? counts.indices : 0);
    mesh_.setEdgeCount(0);
    return fits;
}

void ImplicitSurface::build(const Boundaries::Space& space, Boundaries::Program program, uint32_t resolution) {
    const Boundaries::Wgpu::GpuGeometry geometry{device_, std::move(program)};
    const uint64_t before = Wgpu::errorCount();
    prepare(geometry, space, resolution);
    bool fits = false;
    // Slot, vertex and index overflows can reveal one another; each stage gets a chance to grow before retrying.
    for (int attempt = 0; attempt < 4 && !fits; ++attempt) fits = run(geometry);
    if (!fits) throw Error("implicit surface does not fit the grown buffers");
    if (Wgpu::errorCount() != before) throw Error("the GPU rejected the implicit surface passes");
}
