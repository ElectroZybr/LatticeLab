#pragma once

#include <forcefieldscpu/Stages.hpp>
#include <parallelwgpu/Kernel.hpp>
#include <wgpu/Kernel.hpp>

namespace ForceFields::Wgpu {

/// Леннард-Джонс на GPU: запуск на каждую часть-источник позиций, силы копятся в новой версии.
class Pairs final : public Parallel::Wgpu::KernelAPI {
public:
    Pairs(const ForceFields::Pairs& model, const ParticleDynamics::Particles& particles, ::Wgpu::Device& device);
    void record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) override;

private:
    const ForceFields::Pairs& model_;
    const ParticleDynamics::Particles& particles_;
    ::Wgpu::Kernel kernel_;
    Parallel::Wgpu::Uniforms params_;
};

}
