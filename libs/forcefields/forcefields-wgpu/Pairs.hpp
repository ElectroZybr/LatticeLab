#pragma once

#include <cstdint>

#include <compute-wgpu/Pass.hpp>
#include <forcefields/Signature.hpp>

namespace ForceFields::Wgpu {

inline const ::Wgpu::ShaderSpec kMixLjShader{
    .moduleDir = FORCEFIELDS_SHADERS,
    .file = "MixLj.wgsl",
    .workgroupSize = 64,
    .constants = {{"WORKGROUP", 64}},
};

inline const ::Wgpu::ShaderSpec kPairsShader{
    .moduleDir = FORCEFIELDS_SHADERS,
    .file = "Pairs.wgsl",
    .workgroupSize = 64,
    .constants = {{"WORKGROUP", 64}},
};

inline void mixLj(Compute::WgpuPass& pass, const Data::Wgpu::Field<ElementLj>& elements,
                  const Data::Wgpu::Uniform<LjConfig>& cfg, Compute::Write<Data::Wgpu::Tensor<LjPair, 2>> mix) {
    struct MixInfo { uint32_t types, capacity, dim, _pad; };
    const uint32_t dim = mix.get().extent(0);
    pass.dispatch(kMixLjShader, uint64_t(dim) * dim, elements, cfg, mix,
                  MixInfo{uint32_t(elements.rows()), uint32_t(elements.capacity()), dim, 0u});
}

inline void pairs(Compute::WgpuPass& pass, const Compute::All<Data::Wgpu::Field<Pos>>& allPos,
                  const Compute::All<Data::Wgpu::Field<DataId>>& allIds, Compute::Sum<Data::Wgpu::Field<Force>> force,
                  const Data::Wgpu::Uniform<Boundaries::SpaceBox>& box, const Data::Wgpu::Tensor<LjPair, 2>& mix) {
    const size_t rows = pass.rows();
    if (rows == 0) return;

    struct PairInfo { uint32_t rows, capacity, otherRows, same, mixDim, _pad0, _pad1, _pad2; };
    const auto& mine = allPos[pass.part()];
    const auto& mineIds = allIds[pass.part()];
    const uint32_t capacity = uint32_t(mine.capacity());
    const uint32_t dim = mix.extent(0);
    for (size_t part = 0; part < allPos.size(); ++part) {
        const auto& other = allPos[part];
        if (other.rows() == 0) continue;
        pass.dispatch(
            kPairsShader, rows, mine, other, mineIds, allIds[part], force, box, mix,
            PairInfo{uint32_t(rows), capacity, uint32_t(other.rows()), part == pass.part() ? 1u : 0u, dim, 0u, 0u, 0u});
    }
}

} // namespace ForceFields::Wgpu
