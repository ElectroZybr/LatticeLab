#pragma once

#include <compute/ComputeAPI.hpp>

#include "Pairs.hpp"

namespace ForceFields::Wgpu {

inline void registerKernels(Compute::KernelRegistry& registry) {
    registry.registerImpl<MixLj>("wgpu", mixLj, &kMixLjShader);
    registry.registerImpl<LennardJones>("wgpu", pairs, &kPairsShader);
}

} // namespace ForceFields::Wgpu
