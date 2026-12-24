#pragma once

#include <compute/ComputeAPI.hpp>

#include "Pairs.hpp"

namespace ForceFields::Cpu {

inline void registerKernels(Compute::KernelRegistry& registry) {
    registry.registerImpl<MixLj>("scalar", mixLjScalar, Compute::CpuCaps::None, Compute::CpuExecMode::Part);
    registry.registerImpl<LennardJones>("scalar", pairsScalar, Compute::CpuCaps::None, Compute::CpuExecMode::Part);
}

} // namespace ForceFields::Cpu
