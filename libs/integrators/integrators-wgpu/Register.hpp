#pragma once

#include <compute/ComputeAPI.hpp>

#include "Kdk.hpp"
#include "SyncInvMass.hpp"
#include "Verlet.hpp"

namespace Integrators::Wgpu {

inline void registerKernels(Compute::KernelRegistry& registry) {
    registry.registerImpl<VerletPredict>("wgpu", verletPredict, &kVerletPredictShader);
    registry.registerImpl<VerletCorrect>("wgpu", verletCorrect, &kVerletCorrectShader);
    registry.registerImpl<KdkKickDrift>("wgpu", kdkKickDrift, &kKdkKickDriftShader);
    registry.registerImpl<KdkKick>("wgpu", kdkKick, &kKdkKickShader);
    registry.registerImpl<SyncInvMass>("wgpu", syncInvMass, &kSyncInvMassShader);
}

} // namespace Integrators::Wgpu
