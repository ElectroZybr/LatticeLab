#pragma once

#include <cstdint>

namespace Compute {

/// Битовые флаги возможностей CPU для фильтрации реализаций (`fn.impl(..., CpuCaps::AVX2)`).
enum class CpuCaps : uint32_t {
    None = 0,
    AVX2 = 1u << 0,
    FMA = 1u << 1,
    AVX512 = 1u << 2,
    NEON = 1u << 3,
};

constexpr CpuCaps operator|(CpuCaps a, CpuCaps b) noexcept {
    return static_cast<CpuCaps>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
constexpr CpuCaps operator&(CpuCaps a, CpuCaps b) noexcept {
    return static_cast<CpuCaps>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}
constexpr bool hasCap(CpuCaps available, CpuCaps required) noexcept {
    return (static_cast<uint32_t>(available) & static_cast<uint32_t>(required)) == static_cast<uint32_t>(required);
}

} // namespace Compute

#if defined(__linux__)
#include "Linux.hpp"
#elif defined(_WIN32)
#include "Windows.hpp"
#elif defined(__APPLE__)
#include "Apple.hpp"
#else
#error "Unsupported platform in Compute::Platform"
#endif
