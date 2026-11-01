#pragma once

#include <memory>
#include <vector>

#include <integrators/Stages.hpp>
#include <parallelwgpu/Kernel.hpp>
#include <wgpu/Kernel.hpp>

namespace Integrators::Wgpu {

/// Ядро половины схемы на GPU: одна часть — один запуск; неподвижные строки переписываются.
template<class Model>
class Half final : public Parallel::Wgpu::KernelAPI {
public:
    Half(const Model& model, const ParticleDynamics::Particles& particles, ::Wgpu::Device& device);
    ~Half() override;
    void record(::Wgpu::CommandList& commands, const Parallel::Wgpu::PartIo& io) override;

private:
    const Model& model_;
    const ParticleDynamics::Particles& particles_;
    ::Wgpu::Kernel kernel_;
    Parallel::Wgpu::Uniforms params_;
};

using VerletPredict = Half<Integrators::VerletPredict>;
using VerletCorrect = Half<Integrators::VerletCorrect>;
using KdkKickDrift = Half<Integrators::KdkKickDrift>;
using KdkKick = Half<Integrators::KdkKick>;

extern template class Half<Integrators::VerletPredict>;
extern template class Half<Integrators::VerletCorrect>;
extern template class Half<Integrators::KdkKickDrift>;
extern template class Half<Integrators::KdkKick>;

}
