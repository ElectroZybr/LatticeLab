#pragma once

#include <compute-wgpu/Pass.hpp>
#include <integrators/Kdk.hpp>

namespace Compute {
class Runtime;
}

namespace Integrators::Wgpu {

extern const ::Wgpu::ShaderSpec kKdkKickDriftShader;
extern const ::Wgpu::ShaderSpec kKdkKickShader;

void kdkKickDrift(Compute::WgpuPass& pass, const Data::Wgpu::Field<Pos>& prevPos,
                  Compute::Write<Data::Wgpu::Field<Pos>> pos, Data::Wgpu::Field<Vel>& vel,
                  const Data::Wgpu::Field<Force>& force, const Data::Wgpu::Field<InvMass>& invMass,
                  const Data::Wgpu::Uniform<StepParams>& p);

void kdkKick(Compute::WgpuPass& pass, Data::Wgpu::Field<Vel>& vel, const Data::Wgpu::Field<Force>& force,
             const Data::Wgpu::Field<InvMass>& invMass, const Data::Wgpu::Uniform<StepParams>& p);

/// Регистрирует WGPU-реализации KDK (`wgpu`) с прогревом шейдеров в каталоге `Runtime`.
void registerKdk(Compute::Runtime& rt);

} // namespace Integrators::Wgpu
