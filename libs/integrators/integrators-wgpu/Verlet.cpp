#include "Verlet.hpp"

#include <array>
#include <cstdint>

#include <compute/Runtime.hpp>

namespace Integrators::Wgpu {
namespace {

constexpr std::array<::Wgpu::ShaderConstantCheck, 1> kWorkgroup64{{{"WORKGROUP", 64}}};
struct PartInfo { uint32_t rows, capacity; };

} // namespace

const ::Wgpu::ShaderSpec kVerletPredictShader{
    .moduleDir = INTEGRATORS_SHADERS, .file = "VerletPredict.wgsl", .workgroupSize = 64, .constants = kWorkgroup64};
const ::Wgpu::ShaderSpec kVerletCorrectShader{
    .moduleDir = INTEGRATORS_SHADERS, .file = "VerletCorrect.wgsl", .workgroupSize = 64, .constants = kWorkgroup64};

void verletPredict(Compute::WgpuPass& pass, const Data::Wgpu::Field<Pos>& prevPos,
                   Compute::Write<Data::Wgpu::Field<Pos>> pos, const Data::Wgpu::Field<Vel>& vel,
                   const Compute::Initial<Data::Wgpu::Field<Force>>& prevForce,
                   const Data::Wgpu::Field<InvMass>& invMass, const Data::Wgpu::Uniform<StepParams>& p) {
    pass.dispatch(kVerletPredictShader, pass.rows(), prevPos, pos, vel, prevForce, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(pos.capacity())});
}

void verletCorrect(Compute::WgpuPass& pass, Data::Wgpu::Field<Vel>& vel, const Data::Wgpu::Field<Force>& force,
                   const Compute::Initial<Data::Wgpu::Field<Force>>& prevForce,
                   const Data::Wgpu::Field<InvMass>& invMass, const Data::Wgpu::Uniform<StepParams>& p) {
    pass.dispatch(kVerletCorrectShader, pass.rows(), vel, force, prevForce, invMass, p,
                  PartInfo{uint32_t(pass.rows()), uint32_t(vel.capacity())});
}

void registerVerlet(Compute::Runtime& rt) {
    rt.registerImpl<VerletPredict>("wgpu", verletPredict, &kVerletPredictShader);
    rt.registerImpl<VerletCorrect>("wgpu", verletCorrect, &kVerletCorrectShader);
}

} // namespace Integrators::Wgpu
