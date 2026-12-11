#include "Stages.hpp"

#include <array>
#include <cstring>
#include <filesystem>

#include <boundaries/Materials.hpp>
#include <wgpu/ShaderFile.hpp>

#include "GeometrySource.hpp"

namespace Boundaries::Wgpu {
namespace {

using Data::Wgpu::binding;

struct WrapParams {
    glm::vec3 origin;
    uint32_t rows;
    glm::vec3 size;
    uint32_t mobile;
    glm::vec3 inverse;
    uint32_t capacity;
    glm::uvec3 periodic;
    uint32_t pad;
};
struct ConstrainParams { uint32_t rows, mobile, capacity, passes; };
struct ForceParams {
    uint32_t rows, mobile, capacity, pad0;
    float forceRange, pad1, pad2, pad3;
};

/// A field shader after the geometry machine; its law constants mirror the C++ ones.
::Wgpu::ShaderDesc withGeometry(const char* file) {
    auto kernel = moduleShader(file);
    if (kernel.find("LAW_HARD") != std::string::npos)
        ::Wgpu::requireShaderConstant(kernel, "LAW_HARD", Laws::Hard::id, file);
    if (kernel.find("LAW_SOFT") != std::string::npos)
        ::Wgpu::requireShaderConstant(kernel, "LAW_SOFT", Laws::Soft::id, file);
    return {.source = geometrySource() + kernel, .label = file};
}

}

std::string moduleShader(std::string_view file) {
    return ::Wgpu::readShader(std::filesystem::path(BOUNDARIES_SHADERS) / file);
}

Wrap::Wrap(const Boundaries::Wrap& model, const ParticleDynamics::Particles& particles, ::Wgpu::Device& device)
    : model_(model), particles_(particles),
      kernel_(device, ::Wgpu::ShaderDesc{.source = moduleShader("FieldWrap.wgsl"), .label = "FieldWrap.wgsl"}),
      params_(device, sizeof(WrapParams), "wrap/params") {}

void Wrap::record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) {
    if (!io.rows()) return;
    const auto pos = io.read<Pos>();
    const auto& space = model_.space;
    const WrapParams params{.origin = space.origin(),
                            .rows = uint32_t(io.rows()),
                            .size = space.size(),
                            .mobile = uint32_t(particles_.mobile(io.part())),
                            .inverse = space.inverseSize(),
                            .capacity = uint32_t(pos.capacity()),
                            .periodic = glm::uvec3(space.periodic()),
                            .pad = 0};
    const std::array bindings{binding(0, pos), binding(1, io.write<Pos>()),
                              ::Wgpu::Binding{.binding = 2, .buffer = &params_.write(io.part(), params)}};
    kernel_.record(commands, io.rows(), bindings, timer);
}

Surfaces::Surfaces(const Cpu::WallLaws& laws, ::Wgpu::Device& device)
    : laws_(laws), device_(device),
      materials_(device, {.size = sizeof(Material),
                          .usage = ::Wgpu::BufferUsage::Storage | ::Wgpu::BufferUsage::CopyDestination,
                          .label = "walls/materials"}) {
    refresh();
}

void Surfaces::refresh() {
    const auto& domain = laws_.domain();
    const auto material = laws_.material();
    const bool shape = !geometry_ || version_ != domain.version();
    const bool law = std::memcmp(&material, &material_, sizeof(Material)) != 0;
    if (!shape && !law) return;
    const auto& program = domain.geometry().program();
    if (shape) {
        if (geometry_)
            geometry_->upload(program);
        else
            geometry_ = std::make_unique<Geometry::Wgpu::GpuGeometry>(device_, program);
        version_ = domain.version();
    }
    forceRange_ = checkMaterials(program, std::span(&material, 1));
    device_.writeBuffer(materials_, 0, std::as_bytes(std::span(&material, 1)));
    material_ = material;
}

WallConstraint::WallConstraint(const Boundaries::WallConstraint& model, const ParticleDynamics::Particles& particles,
                               ::Wgpu::Device& device)
    : particles_(particles), surfaces_(model.laws, device), kernel_(device, withGeometry("FieldConstrain.wgsl")),
      params_(device, sizeof(ConstrainParams), "constrain/params") {}

void WallConstraint::record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) {
    if (!io.rows()) return;
    surfaces_.refresh();
    const auto pos = io.read<Pos>();
    const ConstrainParams params{.rows = uint32_t(io.rows()),
                                 .mobile = uint32_t(particles_.mobile(io.part())),
                                 .capacity = uint32_t(pos.capacity()),
                                 .passes = uint32_t(Laws::Hard::ProjectionPasses)};
    const std::array bindings{::Wgpu::Binding{.binding = 0, .buffer = &surfaces_.geometry().code()},
                              ::Wgpu::Binding{.binding = 1, .buffer = &surfaces_.materials()},
                              binding(2, pos),
                              binding(3, io.read<Vel>()),
                              binding(4, io.write<Pos>()),
                              binding(5, io.write<Vel>()),
                              ::Wgpu::Binding{.binding = 6, .buffer = &params_.write(io.part(), params)}};
    kernel_.record(commands, io.rows(), bindings, timer);
}

WallForce::WallForce(const Boundaries::WallForce& model, const ParticleDynamics::Particles& particles,
                     ::Wgpu::Device& device)
    : particles_(particles), surfaces_(model.laws, device), kernel_(device, withGeometry("FieldForces.wgsl")),
      params_(device, sizeof(ForceParams), "forces/params") {}

void WallForce::record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) {
    if (!io.rows()) return;
    surfaces_.refresh();
    const auto pos = io.read<Pos>();
    const ForceParams params{.rows = uint32_t(io.rows()),
                             .mobile = uint32_t(particles_.mobile(io.part())),
                             .capacity = uint32_t(pos.capacity()),
                             .pad0 = 0,
                             .forceRange = surfaces_.forceRange(),
                             .pad1 = 0,
                             .pad2 = 0,
                             .pad3 = 0};
    const std::array bindings{::Wgpu::Binding{.binding = 0, .buffer = &surfaces_.geometry().code()},
                              ::Wgpu::Binding{.binding = 1, .buffer = &surfaces_.materials()},
                              binding(2, pos),
                              binding(3, io.read<Force>()),
                              binding(4, io.write<Force>()),
                              ::Wgpu::Binding{.binding = 5, .buffer = &params_.write(io.part(), params)}};
    kernel_.record(commands, io.rows(), bindings, timer);
}

}
