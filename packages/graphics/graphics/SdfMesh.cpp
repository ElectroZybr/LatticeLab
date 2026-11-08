#include "SdfMesh.hpp"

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
#include <transfercpu/Storage.hpp>

namespace {

using Error = Lattice::Exception<SdfMesh>;

struct Params {
    glm::vec4 origin;
    glm::uvec4 bricks;
    glm::uvec4 capacity;
};

struct Counters { uint32_t slots, vertices, indices, edges; };

constexpr uint32_t BrickCells = SdfMesh::Brick * SdfMesh::Brick * SdfMesh::Brick;
constexpr uint32_t BrickCorners = (SdfMesh::Brick + 1) * (SdfMesh::Brick + 1) * (SdfMesh::Brick + 1);
constexpr uint32_t SlotWords = BrickCorners + BrickCells;

/// The kernel text; its constants mirror the C++ code and are checked when it is read.
std::string kernelSource() {
    auto text = Wgpu::readShader(std::filesystem::path(GRAPHICS_SHADERS) / "SdfMesh.wgsl");
    Wgpu::requireShaderConstant(text, "BRICK", SdfMesh::Brick, "sdf-mesh");
    Wgpu::requireShaderConstant(text, "SLOT_WORDS", SlotWords, "sdf-mesh");
    return text;
}

constexpr std::array<Wgpu::LayoutEntry, 9> Entries{{
    {.binding = 0, .type = Wgpu::BindingType::ReadOnlyStorage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 1, .type = Wgpu::BindingType::Uniform, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 2, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 3, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 4, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 5, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 6, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 7, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
    {.binding = 8, .type = Wgpu::BindingType::Storage, .visibility = Wgpu::ShaderStage::Compute},
}};

std::unique_ptr<Wgpu::Buffer> storage(Wgpu::Device& device, uint64_t bytes, const char* label) {
    return std::make_unique<Wgpu::Buffer>(
        device,
        Wgpu::BufferDesc{.size = std::max<uint64_t>(bytes, 4), .usage = Wgpu::BufferUsage::Storage, .label = label});
}

}

struct SdfMesh::Pipelines {
    Pipelines(Wgpu::Device& device, Wgpu::BindingLayout& layout, const Boundaries::Program& program)
        : shader(device, {.source = Boundaries::Wgpu::geometrySource() +
                                    Boundaries::Wgpu::generateDistance(program, "sdfDistance") + kernelSource(),
                          .label = "sdf-mesh"}),
          clear(device, shader, {.layouts = {&layout}, .entry = "clear", .label = "sdf-mesh/clear"}),
          classify(device, shader, {.layouts = {&layout}, .entry = "classify", .label = "sdf-mesh/classify"}),
          sample(device, shader, {.layouts = {&layout}, .entry = "sample", .label = "sdf-mesh/sample"}),
          place(device, shader, {.layouts = {&layout}, .entry = "place", .label = "sdf-mesh/place"}),
          connect(device, shader, {.layouts = {&layout}, .entry = "connect", .label = "sdf-mesh/connect"}),
          outline(device, shader, {.layouts = {&layout}, .entry = "outline", .label = "sdf-mesh/outline"}) {}

    Wgpu::Shader shader;
    Wgpu::ComputePipeline clear, classify, sample, place, connect, outline;
};

SdfMesh::SdfMesh(Wgpu::Device& device, Transfer::Input* boundaries, uint32_t resolution)
    : GpuMesh(device, "sdf-mesh"), resolution(resolution), input_(boundaries), device_(device),
      layout_(device, Entries, "sdf-mesh"),
      params_(device, {.size = sizeof(Params),
                       .usage = Wgpu::BufferUsage::Uniform | Wgpu::BufferUsage::CopyDestination,
                       .label = "sdf-mesh/params"}),
      counters_(device, {.size = sizeof(Counters),
                         .usage = Wgpu::BufferUsage::Storage | Wgpu::BufferUsage::CopyDestination |
                                  Wgpu::BufferUsage::CopySource,
                         .label = "sdf-mesh/counters"}) {
    build();
}

SdfMesh::~SdfMesh() = default;

void SdfMesh::set(const Boundaries::Space& space, Boundaries::Program program) {
    space_.emplace(space);
    if (geometry_)
        geometry_->upload(std::move(program));
    else
        geometry_ = std::make_unique<Boundaries::Wgpu::GpuGeometry>(device_, std::move(program));
    ++version_;
}

bool SdfMesh::update() {
    if (input_)
        if (const auto latest = input_->latest(); latest && latest->stamp() != arrived_) {
            auto published = Boundaries::Published::decode(Transfer::Cpu::map(*latest));
            set(published.space, std::move(published.program));
            arrived_ = latest->stamp();
        }
    if (version_ == builtVersion_ && resolution == builtResolution_) return false;
    build();
    return true;
}

void SdfMesh::prepare(const Boundaries::Wgpu::GpuGeometry& geometry, const Boundaries::Space& space) {
    if (!resolution) throw Error("resolution must be positive");
    const glm::vec3 size = space.size();
    const float cell = std::max({size.x, size.y, size.z}) / float(resolution);
    const glm::uvec3 bricks = glm::max(glm::uvec3(glm::ceil(size / (cell * float(Brick)))), glm::uvec3(1u));
    grid_ = {.origin = space.origin(), .cellSize = glm::vec3(cell), .cells = bricks * Brick};
    if (bricks != bricks_) {
        bricks_ = bricks;
        const uint64_t total = uint64_t(bricks.x) * bricks.y * bricks.z;
        slotOf_ = storage(device_, total * 4, "sdf-mesh/slot-of");
        // A first guess from the area of the box in bricks; run() grows what overflows.
        const uint64_t area =
            2ull * (uint64_t(bricks.x) * bricks.y + uint64_t(bricks.y) * bricks.z + uint64_t(bricks.z) * bricks.x);
        capacity_ = {uint32_t(std::min(total, area * 2)), 0, 0};
        capacity_[1] = capacity_[0] * 128;
        capacity_[2] = capacity_[1] * 7;
        capacity_[3] = capacity_[1] * 3;
        brickOf_.reset();
    }
    const auto structure = Boundaries::Wgpu::structure(geometry.program());
    if (!pipelines_ || structure != structure_) {
        structure_ = structure;
        pipelines_.reset();
        pipelines_ = std::make_unique<Pipelines>(device_, layout_, geometry.program());
    }
}

bool SdfMesh::run(const Boundaries::Wgpu::GpuGeometry& geometry) {
    if (!brickOf_ || brickOf_->size() < uint64_t(capacity_[0]) * 4) {
        brickOf_ = storage(device_, uint64_t(capacity_[0]) * 4, "sdf-mesh/brick-of");
        slotData_ = storage(device_, uint64_t(capacity_[0]) * SlotWords * 4, "sdf-mesh/slot-data");
    }
    reserve(uint64_t(capacity_[1]) * sizeof(MeshVertex), uint64_t(capacity_[2]) * sizeof(uint32_t));
    reserveEdges(uint64_t(capacity_[3]) * sizeof(MeshEdge));

    const std::array bindings{
        Wgpu::Binding{.binding = 0, .buffer = &geometry.code()}, Wgpu::Binding{.binding = 1, .buffer = &params_},
        Wgpu::Binding{.binding = 2, .buffer = &counters_},       Wgpu::Binding{.binding = 3, .buffer = slotOf_.get()},
        Wgpu::Binding{.binding = 4, .buffer = brickOf_.get()},   Wgpu::Binding{.binding = 5, .buffer = slotData_.get()},
        Wgpu::Binding{.binding = 6, .buffer = vertices()},       Wgpu::Binding{.binding = 7, .buffer = indices()},
        Wgpu::Binding{.binding = 8, .buffer = edges()},
    };
    set_.reset();
    set_ = std::make_unique<Wgpu::BindingSet>(device_, layout_, bindings);

    const uint64_t total = uint64_t(bricks_.x) * bricks_.y * bricks_.z;
    const Params params{
        .origin = glm::vec4(grid_.origin, grid_.cellSize.x),
        .bricks = glm::uvec4(bricks_, uint32_t(total)),
        .capacity = glm::uvec4(capacity_[0], capacity_[1], capacity_[2], capacity_[3]),
    };
    device_.writeBuffer(params_, 0, std::as_bytes(std::span(&params, 1)));
    const Counters zero{};
    device_.writeBuffer(counters_, 0, std::as_bytes(std::span(&zero, 1)));

    Wgpu::CommandList commands{device_};
    {
        Wgpu::ComputePass pass{commands, "sdf-mesh"};
        pass.setBindings(0, *set_);
        pass.setPipeline(pipelines_->clear);
        pass.dispatchCovering(total, 64);
        pass.setPipeline(pipelines_->classify);
        pass.dispatchCovering(total, 64);
        for (auto* stage : {&pipelines_->sample, &pipelines_->place, &pipelines_->connect, &pipelines_->outline}) {
            pass.setPipeline(*stage);
            pass.dispatchCovering(uint64_t(capacity_[0]) * 64, 64);
        }
    }
    commands.submit();

    Counters counts{};
    device_.readBuffer(counters_, 0, std::as_writable_bytes(std::span(&counts, 1)));
    const std::array<uint32_t, 4> needed{counts.slots, counts.vertices, counts.indices, counts.edges};
    bool fits = true;
    for (size_t i = 0; i < 4; ++i)
        if (needed[i] > capacity_[i]) {
            capacity_[i] = needed[i] + needed[i] / 4;
            fits = false;
        }
    activeBricks_ = counts.slots;
    vertexCount_ = counts.vertices;
    setIndexCount(fits ? counts.indices : 0);
    setEdgeCount(fits ? counts.edges : 0);
    return fits;
}

void SdfMesh::build() {
    builtVersion_ = version_;
    builtResolution_ = resolution;
    const auto* geometry = geometry_.get();
    const auto* space = space_ ? &*space_ : nullptr;
    if (!geometry || !space) {
        setIndexCount(0);
        setEdgeCount(0);
        return;
    }
    const uint64_t before = Wgpu::errorCount();
    prepare(*geometry, *space);
    // An overflow grows the capacities and runs again; the counts of the first run are exact.
    if (!run(*geometry) && !run(*geometry)) throw Error("surface does not fit the grown buffers");
    if (Wgpu::errorCount() != before)
        throw Error("the GPU rejected the surface nets passes (see the WGPU error above)");
}
