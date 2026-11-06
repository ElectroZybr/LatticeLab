#pragma once

#include <vector>

#include <integrators/Stages.hpp>
#include <parallelwgpu/Kernel.hpp>
#include <wgpu/Kernel.hpp>

namespace Integrators::Wgpu {

// Ядра половин на GPU: одна часть — один запуск; неподвижные строки переписываются.

class VerletPredict final : public Parallel::Wgpu::KernelAPI {
public:
    VerletPredict(const Integrators::VerletPredict& model, const ParticleDynamics::Particles& particles,
                  ::Wgpu::Device& device);
    void record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) override;

private:
    const Integrators::VerletPredict& model_;
    const ParticleDynamics::Particles& particles_;
    ::Wgpu::Kernel kernel_;
    Parallel::Wgpu::Uniforms params_;
};

class VerletCorrect final : public Parallel::Wgpu::KernelAPI {
public:
    VerletCorrect(const Integrators::VerletCorrect& model, const ParticleDynamics::Particles& particles,
                  ::Wgpu::Device& device);
    void record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) override;

private:
    const Integrators::VerletCorrect& model_;
    const ParticleDynamics::Particles& particles_;
    ::Wgpu::Kernel kernel_;
    Parallel::Wgpu::Uniforms params_;
};

class KdkKickDrift final : public Parallel::Wgpu::KernelAPI {
public:
    KdkKickDrift(const Integrators::KdkKickDrift& model, const ParticleDynamics::Particles& particles,
                 ::Wgpu::Device& device);
    void record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) override;

private:
    const Integrators::KdkKickDrift& model_;
    const ParticleDynamics::Particles& particles_;
    ::Wgpu::Kernel kernel_;
    Parallel::Wgpu::Uniforms params_;
};

class KdkKick final : public Parallel::Wgpu::KernelAPI {
public:
    KdkKick(const Integrators::KdkKick& model, const ParticleDynamics::Particles& particles, ::Wgpu::Device& device);
    void record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) override;

private:
    const Integrators::KdkKick& model_;
    const ParticleDynamics::Particles& particles_;
    ::Wgpu::Kernel kernel_;
    Parallel::Wgpu::Uniforms params_;
};

}
