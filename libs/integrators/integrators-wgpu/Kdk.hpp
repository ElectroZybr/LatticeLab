#pragma once

#include <compute-wgpu/Pass.hpp>
#include <integrators/Signature.hpp>

namespace Integrators::Wgpu {

inline const ::Wgpu::ShaderSpec kKdkKickDriftShader{
    .moduleDir = INTEGRATORS_SHADERS, .file = "KdkKickDrift.wgsl", .workgroupSize = 64};
inline const ::Wgpu::ShaderSpec kKdkKickShader{
    .moduleDir = INTEGRATORS_SHADERS, .file = "KdkKick.wgsl", .workgroupSize = 64};

inline void kdkKickDrift(Compute::WgpuPass& pass, const Data::Wgpu::Field<Pos>& prevPos,
                         Compute::Write<Data::Wgpu::Field<Pos>> pos, Data::Wgpu::Field<Vel>& vel,
                         const Data::Wgpu::Field<Force>& force, const Data::Wgpu::Field<InvMass>& invMass,
                         const Data::Wgpu::Uniform<StepParams>& p) {
    pass.dispatch(kKdkKickDriftShader, pass.rows(), prevPos, pos, vel, force, invMass, p, pass.partInfo(pos));
}

inline void kdkKick(Compute::WgpuPass& pass, Data::Wgpu::Field<Vel>& vel, const Data::Wgpu::Field<Force>& force,
                    const Data::Wgpu::Field<InvMass>& invMass, const Data::Wgpu::Uniform<StepParams>& p) {
    pass.dispatch(kKdkKickShader, pass.rows(), vel, force, invMass, p, pass.partInfo(vel));
}

} // namespace Integrators::Wgpu
