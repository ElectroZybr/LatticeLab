#pragma once

#include <cstdint>

#include <compute-wgpu/Pass.hpp>
#include <compute/Runtime.hpp>
#include <forcefields/Signature.hpp>

namespace ForceFields::Wgpu {

inline const ::Wgpu::ShaderSpec kPairsShader{
    .moduleDir = FORCEFIELDS_SHADERS,
    .file = "Pairs.wgsl",
    .workgroupSize = 64,
    .constants = {{"WORKGROUP", 64}},
};

inline void pairs(Compute::WgpuPass& pass, const Compute::All<Data::Wgpu::Field<Pos>>& allPos,
                  Compute::Sum<Data::Wgpu::Field<Force>> force, const Data::Wgpu::Uniform<Boundaries::SpaceBox>& box,
                  const Data::Wgpu::Uniform<LennardJones>& potential) {
    const size_t rows = pass.rows();
    if (rows == 0) return;

    struct PairInfo { uint32_t rows, capacity, otherRows, same; };
    const auto& mine = allPos[pass.part()];
    const uint32_t capacity = uint32_t(mine.capacity());
    for (size_t part = 0; part < allPos.size(); ++part) {
        const auto& other = allPos[part];
        if (other.rows() == 0) continue;
        pass.dispatch(kPairsShader, rows, mine, other, force, box, potential,
                      PairInfo{uint32_t(rows), capacity, uint32_t(other.rows()), part == pass.part() ? 1u : 0u});
    }
}

inline void registerPairs(Compute::Runtime& rt) { rt.registerImpl<Pairs>("wgpu", pairs, &kPairsShader); }

} // namespace ForceFields::Wgpu
