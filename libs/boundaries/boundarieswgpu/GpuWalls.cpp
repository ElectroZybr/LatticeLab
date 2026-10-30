#include "GpuWalls.hpp"

#include <array>
#include <algorithm>
#include <limits>
#include <span>
#include <string>

#include <boundaries/Materials.hpp>
#include <lattice-tools/Exception.hpp>
#include <wgpu/ComputePass.hpp>
#include <wgpu/ShaderFile.hpp>

#include "GeometrySource.hpp"
#include "GpuGeometry.hpp"

namespace Boundaries::Wgpu {

using Error = Lattice::Exception<GpuWalls>;

namespace {

struct Params {
    uint32_t rows, x, y, z;
    uint32_t a, b, c, passes;
    float forceRange, pad0, pad1, pad2;
};

/// Word offset of a f32 column of the table.
uint32_t column(const ::Wgpu::GpuSoA::View& view, const std::string& name) {
    std::string names;
    for (const auto& column : view.columns) {
        if (column.name == name) {
            if (!column.type.is<float>() || column.offset % 4)
                throw Error("column '{}' is not a word-aligned f32 column", name);
            if (column.offset / 4 > std::numeric_limits<uint32_t>::max())
                throw Error("column '{}' exceeds the shader address range", name);
            return uint32_t(column.offset / 4);
        }
        names += (names.empty() ? "" : ", ") + column.name;
    }
    throw Error("particle table has no column '{}'; columns: [{}]", name, names);
}

// Bind only the interval used by the kernel, excluding unrelated columns and allocation
// headroom. Uniform column offsets become relative to this aligned interval.
::Wgpu::Binding tableBinding(const ::Wgpu::GpuSoA::View& view, size_t rows, std::span<uint32_t> columns,
                             uint32_t binding) {
    if (rows > view.rows || rows > std::numeric_limits<uint32_t>::max())
        throw Error("{} rows requested from a table with {}", rows, view.rows);
    const auto limits = view.buffer.device().limits();
    const auto alignment = limits.storageBindingOffsetAlignment;
    if (!alignment || !limits.maxStorageBinding) throw Error("storage binding limits unavailable");
    const auto [first, last] = std::minmax_element(columns.begin(), columns.end());
    const uint64_t begin = uint64_t(*first) * sizeof(float) / alignment * alignment;
    const uint64_t end = (uint64_t(*last) + rows) * sizeof(float);
    if (end > view.buffer.size()) throw Error("particle columns exceed their buffer");
    const auto size = end - begin;
    if (size > limits.maxStorageBinding)
        throw Error("particle column interval of {} bytes exceeds maxStorageBufferBindingSize {}; use a smaller table",
                    size, limits.maxStorageBinding);
    for (auto& offset : columns) offset -= uint32_t(begin / sizeof(float));
    return {.binding = binding, .buffer = &view.buffer, .offset = begin, .size = size};
}

/// The walls kernel after the geometry machine; its constants mirror the C++ code and are
/// checked when the shader is read.
std::string wallsSource() {
    auto kernel = moduleShader("Walls.wgsl");
    ::Wgpu::requireShaderConstant(kernel, "WORKGROUP", GpuWalls::WorkgroupSize, "walls");
    ::Wgpu::requireShaderConstant(kernel, "LAW_HARD", Laws::Hard::id, "walls");
    ::Wgpu::requireShaderConstant(kernel, "LAW_SOFT", Laws::Soft::id, "walls");
    return geometrySource() + kernel;
}

constexpr std::array<::Wgpu::LayoutEntry, 4> WallEntries{{
    {.binding = 0, .type = ::Wgpu::BindingType::ReadOnlyStorage, .visibility = ::Wgpu::ShaderStage::Compute},
    {.binding = 1, .type = ::Wgpu::BindingType::ReadOnlyStorage, .visibility = ::Wgpu::ShaderStage::Compute},
    {.binding = 2, .type = ::Wgpu::BindingType::Storage, .visibility = ::Wgpu::ShaderStage::Compute},
    {.binding = 3, .type = ::Wgpu::BindingType::Uniform, .visibility = ::Wgpu::ShaderStage::Compute},
}};

constexpr std::array<::Wgpu::LayoutEntry, 4> DistanceEntries{{
    {.binding = 0, .type = ::Wgpu::BindingType::ReadOnlyStorage, .visibility = ::Wgpu::ShaderStage::Compute},
    {.binding = 1, .type = ::Wgpu::BindingType::ReadOnlyStorage, .visibility = ::Wgpu::ShaderStage::Compute},
    {.binding = 2, .type = ::Wgpu::BindingType::Storage, .visibility = ::Wgpu::ShaderStage::Compute},
    {.binding = 3, .type = ::Wgpu::BindingType::Uniform, .visibility = ::Wgpu::ShaderStage::Compute},
}};

::Wgpu::BufferDesc uniform(size_t size, const char* label) {
    return {.size = size, .usage = ::Wgpu::BufferUsage::Uniform | ::Wgpu::BufferUsage::CopyDestination, .label = label};
}

}

/// One stage: its pipeline, parameters and the bind group over the current buffers.
struct GpuWalls::Stage {
    Stage(::Wgpu::Device& device, ::Wgpu::Shader& shader, ::Wgpu::BindingLayout& layout, const char* entry,
          bool velocities)
        : pipeline(device, shader, {.layouts = {&layout}, .entry = entry, .label = std::string("walls/") + entry}),
          params(device, uniform(sizeof(Params), "walls/params")), velocities(velocities), name(entry) {}

    ::Wgpu::ComputePipeline pipeline;
    ::Wgpu::Buffer params;
    bool velocities;
    std::string_view name; // pass label and timer interval
    std::unique_ptr<::Wgpu::BindingSet> set;
    const ::Wgpu::Buffer* table = nullptr;
    uint64_t tableGeneration = ~0ull, geometryGeneration = ~0ull;
    uint64_t tableOffset = 0, tableSize = 0;
};

namespace {
/// wgpu reports invalid shaders and pipelines when they are created: surface it there
/// instead of as a failed submit later.
void requireNoNewErrors(uint64_t before, const char* what) {
    if (::Wgpu::errorCount() != before)
        throw Error("{}: the GPU rejected the shader or pipeline (see the WGPU error above)", what);
}
}

GpuWalls::GpuWalls(const GpuGeometry& geometry, ParticleLayout layout, std::vector<Material> materials)
    : errorsBefore_(::Wgpu::errorCount()), geometry_(geometry), layout_(std::move(layout)),
      materials_(std::move(materials)), forceRange_(checkMaterials(geometry_.program(), materials_)),
      materialBuffer_(geometry.device(), {.size = materials_.size() * sizeof(Material),
                                          .usage = ::Wgpu::BufferUsage::Storage | ::Wgpu::BufferUsage::CopyDestination,
                                          .label = "walls/materials"}),
      bindings_(geometry.device(), WallEntries, "walls"),
      shader_(geometry.device(), {.source = wallsSource(), .label = "walls"}),
      constrain_(std::make_unique<Stage>(geometry.device(), shader_, bindings_, "constrain", true)),
      forces_(std::make_unique<Stage>(geometry.device(), shader_, bindings_, "forces", false)) {
    geometry.device().writeBuffer(materialBuffer_, 0, std::as_bytes(std::span(materials_)));
    requireNoNewErrors(errorsBefore_, "walls");
}

GpuWalls::~GpuWalls() = default;

void GpuWalls::record(::Wgpu::CommandList& commands, ::Wgpu::GpuSoA& particles, size_t rows, Stage& stage,
                      ::Wgpu::Timer* timer) {
    if (!rows) return;
    auto& device = geometry_.device();
    particles.read([&](const ::Wgpu::GpuSoA::View& view) {
        if (rows > view.rows) throw Error("{} rows of a table with {}", rows, view.rows);
        const bool v = stage.velocities;
        std::array columns{column(view, layout_.x),
                           column(view, layout_.y),
                           column(view, layout_.z),
                           column(view, v ? layout_.vx : layout_.fx),
                           column(view, v ? layout_.vy : layout_.fy),
                           column(view, v ? layout_.vz : layout_.fz)};
        const auto table = tableBinding(view, rows, columns, 2);
        const Params params{
            .rows = uint32_t(rows),
            .x = columns[0],
            .y = columns[1],
            .z = columns[2],
            .a = columns[3],
            .b = columns[4],
            .c = columns[5],
            .passes = uint32_t(Laws::Hard::ProjectionPasses),
            .forceRange = forceRange_,
            .pad0 = 0,
            .pad1 = 0,
            .pad2 = 0,
        };
        device.writeBuffer(stage.params, 0, std::as_bytes(std::span(&params, 1)));
        if (!stage.set || stage.table != &view.buffer || stage.tableGeneration != view.generation ||
            stage.geometryGeneration != geometry_.generation() || stage.tableOffset != table.offset ||
            stage.tableSize != table.size) {
            const std::array bindings{
                ::Wgpu::Binding{.binding = 0, .buffer = &geometry_.code()},
                ::Wgpu::Binding{.binding = 1, .buffer = &materialBuffer_},
                table,
                ::Wgpu::Binding{.binding = 3, .buffer = &stage.params},
            };
            stage.set.reset();
            stage.set = std::make_unique<::Wgpu::BindingSet>(device, bindings_, bindings);
            stage.table = &view.buffer;
            stage.tableGeneration = view.generation;
            stage.geometryGeneration = geometry_.generation();
            stage.tableOffset = table.offset;
            stage.tableSize = table.size;
        }
    });
    ::Wgpu::ComputePass pass{commands, stage.name, timer};
    pass.setPipeline(stage.pipeline);
    pass.setBindings(0, *stage.set);
    pass.dispatchCovering(rows, WorkgroupSize);
}

void GpuWalls::addForces(::Wgpu::CommandList& commands, ::Wgpu::GpuSoA& particles, size_t rows, ::Wgpu::Timer* timer) {
    if (forceRange_ > 0.0f) record(commands, particles, rows, *forces_, timer);
}

void GpuWalls::constrain(::Wgpu::CommandList& commands, ::Wgpu::GpuSoA& particles, size_t rows, ::Wgpu::Timer* timer) {
    record(commands, particles, rows, *constrain_, timer);
}

struct GpuDistances::State {
    State(::Wgpu::Device& device, const std::string& distance)
        : layout(device, DistanceEntries, "distances"),
          shader(device,
                 {.source = geometrySource() + distance + moduleShader("Distances.wgsl"), .label = "distances"}),
          pipeline(device, shader, {.layouts = {&layout}, .label = "distances"}),
          params(device, uniform(16, "distances/params")) {}

    ::Wgpu::BindingLayout layout;
    ::Wgpu::Shader shader;
    ::Wgpu::ComputePipeline pipeline;
    ::Wgpu::Buffer params;
    std::unique_ptr<::Wgpu::BindingSet> set; // kept until the next call
};

GpuDistances::GpuDistances(const GpuGeometry& geometry, DistanceSource source) : geometry_(geometry), source_(source) {
    build();
}

void GpuDistances::build() {
    const uint64_t before = ::Wgpu::errorCount();
    structure_ = structure(geometry_.program());
    state_.reset();
    state_ = std::make_unique<State>(geometry_.device(), source_(geometry_.program(), "pointDistance"));
    requireNoNewErrors(before, "distances");
}

GpuDistances::~GpuDistances() = default;

void GpuDistances::evaluate(::Wgpu::CommandList& commands, ::Wgpu::GpuSoA& points, const ParticleLayout& layout,
                            size_t rows, ::Wgpu::Buffer& distances) {
    if (!rows) return;
    if (rows > distances.size() / sizeof(float))
        throw Lattice::Exception<GpuDistances>("output of {} bytes for {} distances", distances.size(), rows);
    if (rows > geometry_.device().limits().maxStorageBinding / sizeof(float))
        throw Lattice::Exception<GpuDistances>("distance output exceeds maxStorageBufferBindingSize; split the batch");
    if (structure(geometry_.program()) != structure_) build();
    auto& set = state_->set;
    points.read([&](const ::Wgpu::GpuSoA::View& view) {
        std::array columns{column(view, layout.x), column(view, layout.y), column(view, layout.z)};
        const auto table = tableBinding(view, rows, columns, 1);
        const std::array<uint32_t, 4> params{uint32_t(rows), columns[0], columns[1], columns[2]};
        geometry_.device().writeBuffer(state_->params, 0, std::as_bytes(std::span(params)));
        const std::array bindings{
            ::Wgpu::Binding{.binding = 0, .buffer = &geometry_.code()},
            table,
            ::Wgpu::Binding{.binding = 2, .buffer = &distances, .size = rows * sizeof(float)},
            ::Wgpu::Binding{.binding = 3, .buffer = &state_->params},
        };
        set.reset();
        set = std::make_unique<::Wgpu::BindingSet>(geometry_.device(), state_->layout, bindings);
    });
    ::Wgpu::ComputePass pass{commands, "distances"};
    pass.setPipeline(state_->pipeline);
    pass.setBindings(0, *set);
    pass.dispatchCovering(rows, 64);
}

}
