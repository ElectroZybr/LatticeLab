#pragma once

#include <compute/ComputeAPI.hpp>

#include "Kdk.hpp"
#include "SyncInvMass.hpp"
#include "Verlet.hpp"

namespace Integrators::Cpu {

inline void registerKernels(Compute::KernelRegistry& registry) {
    registry.registerImpl<VerletPredict>("scalar", verletPredictScalar);
    registry.registerImpl<VerletCorrect>("scalar", verletCorrectScalar);
    registry.registerImpl<KdkKickDrift>("scalar", kdkKickDriftScalar);
    registry.registerImpl<KdkKick>("scalar", kdkKickScalar);
    registry.registerImpl<SyncInvMass>("scalar", syncInvMassScalar);
#if defined(__x86_64__) || defined(_M_X64)
    constexpr auto kAvx2 = Compute::CpuCaps::AVX2 | Compute::CpuCaps::FMA;
    registry.registerImpl<VerletPredict>("avx2", verletPredictAvx2, kAvx2);
    registry.registerImpl<VerletCorrect>("avx2", verletCorrectAvx2, kAvx2);
    registry.registerImpl<KdkKickDrift>("avx2", kdkKickDriftAvx2, kAvx2);
    registry.registerImpl<KdkKick>("avx2", kdkKickAvx2, kAvx2);
#endif
}

} // namespace Integrators::Cpu
