#pragma once

#include <compute/ComputeAPI.hpp>

#include "Walls.hpp"
#include "Wrap.hpp"

namespace Boundaries::Cpu {

inline void registerKernels(Compute::KernelRegistry& registry) {
    registry.registerImpl<Wrap>("scalar", wrapScalar);
    registry.registerImpl<WallConstraint>("scalar", wallConstraintScalar);
    registry.registerImpl<WallForce>("scalar", wallForceScalar);
}

} // namespace Boundaries::Cpu
