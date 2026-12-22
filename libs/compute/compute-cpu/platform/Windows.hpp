#pragma once

#include <intrin.h>

namespace Compute::Platform {

inline CpuCaps supportedCaps() noexcept {
#if defined(_M_X64)
    int info[4]{};
    __cpuid(info, 0);
    const int maxLeaf = info[0];
    CpuCaps caps = CpuCaps::None;
    if (maxLeaf >= 1) {
        __cpuid(info, 1);
        const bool osxsave = (info[2] & (1 << 27)) != 0;
        const bool avx = (info[2] & (1 << 28)) != 0;
        const bool fma = (info[2] & (1 << 12)) != 0;
        if (osxsave && avx && ((_xgetbv(0) & 0x6) == 0x6)) {
            if (fma) caps = caps | CpuCaps::FMA;
            if (maxLeaf >= 7) {
                int info7[4]{};
                __cpuidex(info7, 7, 0);
                if (info7[1] & (1 << 5)) caps = caps | CpuCaps::AVX2;
                if (info7[1] & (1 << 16)) caps = caps | CpuCaps::AVX512;
            }
        }
    }
    return caps;
#elif defined(_M_ARM64)
    return CpuCaps::NEON;
#else
    return CpuCaps::None;
#endif
}

} // namespace Compute::Platform

#define COMPUTE_TARGET_AVX2
