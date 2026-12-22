#pragma once

#include <compute-wgpu/Pass.hpp>
#include <integrators/Signature.hpp>

namespace Integrators::Wgpu {

inline const ::Wgpu::ShaderSpec kVerletPredictShader{
    .moduleDir = INTEGRATORS_SHADERS, .file = "VerletPredict.wgsl", .workgroupSize = 64};
inline const ::Wgpu::ShaderSpec kVerletCorrectShader{
    .moduleDir = INTEGRATORS_SHADERS, .file = "VerletCorrect.wgsl", .workgroupSize = 64};

inline void verletPredict(Compute::WgpuPass& pass, const Data::Wgpu::Field<Pos>& prevPos,
                          Compute::Write<Data::Wgpu::Field<Pos>> pos, const Data::Wgpu::Field<Vel>& vel,
                          const Compute::Initial<Data::Wgpu::Field<Force>>& prevForce,
                          const Data::Wgpu::Field<InvMass>& invMass, const Data::Wgpu::Uniform<StepParams>& p) {
    pass.dispatch(kVerletPredictShader, pass.rows(), prevPos, pos, vel, prevForce, invMass, p, pass.partInfo(pos));
}

inline void verletCorrect(Compute::WgpuPass& pass, Data::Wgpu::Field<Vel>& vel, const Data::Wgpu::Field<Force>& force,
                          const Compute::Initial<Data::Wgpu::Field<Force>>& prevForce,
                          const Data::Wgpu::Field<InvMass>& invMass, const Data::Wgpu::Uniform<StepParams>& p) {
    pass.dispatch(kVerletCorrectShader, pass.rows(), vel, force, prevForce, invMass, p, pass.partInfo(vel));
}

} // namespace Integrators::Wgpu
