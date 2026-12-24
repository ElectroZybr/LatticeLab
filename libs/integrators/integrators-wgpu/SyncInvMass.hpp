#pragma once

#include <compute-wgpu/Pass.hpp>
#include <integrators/Signature.hpp>

namespace Integrators::Wgpu {

inline const ::Wgpu::ShaderSpec kSyncInvMassShader{
    .moduleDir = INTEGRATORS_SHADERS,
    .file = "SyncInvMass.wgsl",
    .workgroupSize = 64,
    .constants = {{"WORKGROUP", 64}},
};

inline void syncInvMass(Compute::WgpuPass& pass, const Data::Wgpu::Field<DataId>& dataId,
                        const Data::Wgpu::Field<ElementMass>& masses,
                        Compute::Write<Data::Wgpu::Field<InvMass>> invMass) {
    struct SyncInfo { uint32_t rows, types; };
    pass.dispatch(kSyncInvMassShader, pass.rows(), dataId, masses, invMass,
                  SyncInfo{uint32_t(pass.rows()), uint32_t(masses.rows())});
}

} // namespace Integrators::Wgpu
