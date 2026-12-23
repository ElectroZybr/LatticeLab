#pragma once

#include <compute/ComputeAPI.hpp>

#include "Walls.hpp"
#include "Wrap.hpp"

namespace Boundaries::Wgpu {

inline void registerKernels(Compute::KernelRegistry& registry) {
    registry.registerImpl<Wrap>("wgpu", wrap, &kWrapShader);
    registry.registerImpl<WallConstraint>("wgpu", wallConstraint, &kWallConstraintShader);
    registry.registerImpl<WallForce>("wgpu", wallForce, &kWallForceShader);
}

} // namespace Boundaries::Wgpu
