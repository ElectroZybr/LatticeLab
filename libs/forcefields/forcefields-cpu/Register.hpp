#pragma once

#include <compute/ComputeAPI.hpp>

#include "Pairs.hpp"

namespace ForceFields::Cpu {

inline void registerKernels(Compute::KernelRegistry& registry) { registry.registerImpl<Pairs>("scalar", pairsScalar); }

} // namespace ForceFields::Cpu
