#pragma once

#include <compute/ComputeAPI.hpp>

#include "Pairs.hpp"

namespace ForceFields::Wgpu {

inline void registerKernels(Compute::KernelRegistry& registry) {
    registry.registerImpl<Pairs>("wgpu", pairs, &kPairsShader);
}

} // namespace ForceFields::Wgpu
