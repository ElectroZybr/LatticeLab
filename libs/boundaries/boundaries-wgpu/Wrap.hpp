#pragma once

#include <boundaries/Signature.hpp>
#include <compute-wgpu/Pass.hpp>

namespace Boundaries::Wgpu {

inline const ::Wgpu::ShaderSpec kWrapShader{
    .moduleDir = BOUNDARIES_SHADERS, .file = "FieldWrap.wgsl", .workgroupSize = 64};

inline void wrap(Compute::WgpuPass& pass, Data::Wgpu::Field<Pos>& pos, const Data::Wgpu::Uniform<SpaceBox>& space) {
    pass.dispatch(kWrapShader, pass.rows(), pos, space, pass.partInfo(pos));
}

} // namespace Boundaries::Wgpu
