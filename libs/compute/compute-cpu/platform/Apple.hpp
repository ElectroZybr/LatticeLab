#pragma once

#if defined(__x86_64__)
#include <cstdint>
#endif

namespace Compute::Platform {

inline CpuCaps supportedCaps() noexcept {
#if defined(__aarch64__)
    return CpuCaps::NEON;
#elif defined(__x86_64__)
    CpuCaps caps = CpuCaps::None;
    if (__builtin_cpu_supports("avx2")) caps = caps | CpuCaps::AVX2;
    if (__builtin_cpu_supports("fma")) caps = caps | CpuCaps::FMA;
    if (__builtin_cpu_supports("avx512f")) caps = caps | CpuCaps::AVX512;
    return caps;
#else
    return CpuCaps::None;
#endif
}

} // namespace Compute::Platform

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define COMPUTE_TARGET_AVX2 __attribute__((target("avx2,fma")))
#else
#define COMPUTE_TARGET_AVX2
#endif
