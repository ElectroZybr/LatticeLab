#include "Kdk.hpp"

#include <array>
#include <cstdint>

#include <compute/Runtime.hpp>

namespace Integrators::Wgpu {
namespace {

constexpr std::array<::Wgpu::ShaderConstantCheck, 1> kWorkgroup64{{{"WORKGROUP", 64}}};
struct PartInfo { uint32_t rows, capacity; };

} // namespace

const ::Wgpu::ShaderSpec kKdkKickDriftShader{
    .moduleDir = INTEGRATORS_SHADERS, .file = "KdkKickDrift.wgsl", .workgroupSize = 64, .constants = kWorkgroup64};
const ::Wgpu::ShaderSpec kKdkKickShader{
    .moduleDir = INTEGRATORS_SHADERS, .file = "KdkKick.wgsl", .workgroupSize = 64, .constants = kWorkgroup64};

void kdkKickDrift(Compute::WgpuPass& pass, const Data::Wgpu::Field<Pos>& prevPos,
                  Compute::Write<Data::Wgpu::Field<Pos>> pos, Data::Wgpu::Field<Vel>& vel,
                  const Data::Wgpu::Field<Force>& force, const Data::Wgpu::Field<InvMass>& invMass,
                  const Data::Wgpu::Uniform<StepParams>& p) {
    pass.dispatch(kKdkKickDriftShader, pass.rows(), prevPos, pos, vel, force, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(pos.capacity())});
}

void kdkKick(Compute::WgpuPass& pass, Data::Wgpu::Field<Vel>& vel, const Data::Wgpu::Field<Force>& force,
             const Data::Wgpu::Field<InvMass>& invMass, const Data::Wgpu::Uniform<StepParams>& p) {
    pass.dispatch(kKdkKickShader, pass.rows(), vel, force, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(vel.capacity())});
}

void registerKdk(Compute::Runtime& rt) {
    rt.registerImpl<KdkKickDrift>("wgpu", kdkKickDrift, &kKdkKickDriftShader);
    rt.registerImpl<KdkKick>("wgpu", kdkKick, &kKdkKickShader);
}

} // namespace Integrators::Wgpu
