#include "Stages.hpp"

#include <filesystem>

#include <wgpu/Resources.hpp>

namespace Integrators::Wgpu {
namespace {

using Data::Wgpu::binding;
using Parallel::Wgpu::PartIo;

struct Params {
    uint32_t rows, mobile, capacity;
    float dt;
};

::Wgpu::Kernel kernel(::Wgpu::Device& device, const char* file) {
    return {device, std::filesystem::path(INTEGRATORS_SHADERS) / file};
}

/// Запуск над частью: привязки в порядке шейдера, параметры последними.
void record(::Wgpu::Kernel& kernel, Parallel::Wgpu::Uniforms& uniforms, ::Wgpu::Timer* timer,
            ::Wgpu::CommandList& commands, const PartIo& io, const ParticleDynamics::Particles& particles, float dt,
            std::vector<::Wgpu::Binding> bindings) {
    if (!io.rows()) return;
    const Params params{.rows = uint32_t(io.rows()),
                        .mobile = uint32_t(particles.mobile(io.part())),
                        .capacity = uint32_t(io.read<InvMass>().capacity()),
                        .dt = dt};
    bindings.push_back({.binding = uint32_t(bindings.size()), .buffer = &uniforms.write(io.part(), params)});
    kernel.record(commands, io.rows(), bindings, timer);
}

}

VerletPredict::VerletPredict(const Integrators::VerletPredict& model, const ParticleDynamics::Particles& particles,
                             ::Wgpu::Device& device)
    : model_(model), particles_(particles), kernel_(kernel(device, "VerletPredict.wgsl")),
      params_(device, sizeof(Params), "integrators/params") {}

void VerletPredict::record(::Wgpu::CommandList& commands, const PartIo& io) {
    Wgpu::record(kernel_, params_, timer, commands, io, particles_, model_.dt,
                 {binding(0, io.read<Pos>()), binding(1, io.read<Vel>()), binding(2, io.read<Force>()),
                  binding(3, io.read<InvMass>()), binding(4, io.write<Pos>()), binding(5, io.write<Force>())});
}

VerletCorrect::VerletCorrect(const Integrators::VerletCorrect& model, const ParticleDynamics::Particles& particles,
                             ::Wgpu::Device& device)
    : model_(model), particles_(particles), kernel_(kernel(device, "VerletCorrect.wgsl")),
      params_(device, sizeof(Params), "integrators/params") {}

void VerletCorrect::record(::Wgpu::CommandList& commands, const PartIo& io) {
    Wgpu::record(kernel_, params_, timer, commands, io, particles_, model_.dt,
                 {binding(0, io.read<Vel>()), binding(1, io.read<Force>()), binding(2, io.read<PrevForce>()),
                  binding(3, io.read<InvMass>()), binding(4, io.write<Vel>())});
}

KdkKickDrift::KdkKickDrift(const Integrators::KdkKickDrift& model, const ParticleDynamics::Particles& particles,
                           ::Wgpu::Device& device)
    : model_(model), particles_(particles), kernel_(kernel(device, "KdkKickDrift.wgsl")),
      params_(device, sizeof(Params), "integrators/params") {}

void KdkKickDrift::record(::Wgpu::CommandList& commands, const PartIo& io) {
    Wgpu::record(kernel_, params_, timer, commands, io, particles_, model_.dt,
                 {binding(0, io.read<Pos>()), binding(1, io.read<Vel>()), binding(2, io.read<Force>()),
                  binding(3, io.read<InvMass>()), binding(4, io.write<Pos>()), binding(5, io.write<Vel>()),
                  binding(6, io.write<Force>())});
}

KdkKick::KdkKick(const Integrators::KdkKick& model, const ParticleDynamics::Particles& particles,
                 ::Wgpu::Device& device)
    : model_(model), particles_(particles), kernel_(kernel(device, "KdkKick.wgsl")),
      params_(device, sizeof(Params), "integrators/params") {}

void KdkKick::record(::Wgpu::CommandList& commands, const PartIo& io) {
    Wgpu::record(kernel_, params_, timer, commands, io, particles_, model_.dt,
                 {binding(0, io.read<Vel>()), binding(1, io.read<Force>()), binding(2, io.read<InvMass>()),
                  binding(3, io.write<Vel>())});
}

}
