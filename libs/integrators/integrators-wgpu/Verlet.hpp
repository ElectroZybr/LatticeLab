#pragma once

#include <compute-wgpu/Pass.hpp>
#include <integrators/Verlet.hpp>

namespace Compute {
class Runtime;
}

namespace Integrators::Wgpu {

extern const ::Wgpu::ShaderSpec kVerletPredictShader;
extern const ::Wgpu::ShaderSpec kVerletCorrectShader;

void verletPredict(Compute::WgpuPass& pass, const Data::Wgpu::Field<Pos>& prevPos,
                   Compute::Write<Data::Wgpu::Field<Pos>> pos, const Data::Wgpu::Field<Vel>& vel,
                   const Compute::Initial<Data::Wgpu::Field<Force>>& prevForce,
                   const Data::Wgpu::Field<InvMass>& invMass, const Data::Wgpu::Uniform<StepParams>& p);

void verletCorrect(Compute::WgpuPass& pass, Data::Wgpu::Field<Vel>& vel, const Data::Wgpu::Field<Force>& force,
                   const Compute::Initial<Data::Wgpu::Field<Force>>& prevForce,
                   const Data::Wgpu::Field<InvMass>& invMass, const Data::Wgpu::Uniform<StepParams>& p);

/// Регистрирует WGPU-реализации Verlet (`wgpu`) с прогревом шейдеров в каталоге `Runtime`.
void registerVerlet(Compute::Runtime& rt);

} // namespace Integrators::Wgpu
