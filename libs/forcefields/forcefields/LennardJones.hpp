#pragma once

#include <cmath>
#include <cstdint>

#include <data/Tensor.hpp>

namespace ForceFields {

/// Максимальное число типов частиц в плотной матрице смешений (128×128×16 Б = 256 КБ).
inline constexpr uint32_t kMaxLjSpecies = 128;

/// Глобальные настройки парного потенциала Леннарда-Джонса.
struct LjConfig {
    /// Относительный радиус обрезания: r_cut = cutoffRatio · σ_ij.
    float cutoffRatio = 2.5f;
    float _pad[3]{};
};

/// Предвычисленные коэффициенты пары типов (i, j) по правилу Лоренца — Бертло (16 Б = `vec4<f32>`).
struct LjPair {
    float sigma2 = 0.0f;  // σ_ij²
    float eps24 = 0.0f;   // 24 · ε_ij
    float cutoff2 = 0.0f; // (cutoffRatio · σ_ij)²; 0 выключает пару
    float shift = 0.0f;   // U(r_cut) до сдвига

    static LjPair fromSpecies(float sigmaA, float epsA, float sigmaB, float epsB, float cutoffRatio) noexcept {
        if (sigmaA <= 0.0f || sigmaB <= 0.0f || epsA <= 0.0f || epsB <= 0.0f || cutoffRatio <= 0.0f) return {};
        const float sigma = 0.5f * (sigmaA + sigmaB);
        const float eps = std::sqrt(epsA * epsB);
        const float cutoff = cutoffRatio * sigma;
        const float sigma2 = sigma * sigma;
        const float cutoff2 = cutoff * cutoff;
        const float s2 = sigma2 / cutoff2;
        const float s6 = s2 * s2 * s2;
        return {.sigma2 = sigma2, .eps24 = 24.0f * eps, .cutoff2 = cutoff2, .shift = 4.0f * eps * s6 * (s6 - 1.0f)};
    }
};

using LjMixTable = Data::Tensor<LjPair, 2>;

/// Lennard-Jones parameters: U(r) = 4ε((σ/r)¹² − (σ/r)⁶) − U(cutoff) for r < cutoff, else 0. Shifted
/// to zero at the cutoff, so the energy has no jump there; the force has a small one.
struct LjParams {
    /// Depth of the well, at r = 2^(1/6) σ.
    float epsilon = 1.0f;
    /// Where the potential crosses zero: the size of a particle.
    float sigma = 1.0f;
    /// Pairs farther apart do not feel each other.
    float cutoff = 2.5f;
    float _pad = 0.0f;

    struct Pair {
        /// F = forceOverR · r⃗ — along the separation, positive pushes apart.
        float forceOverR = 0.0f;
        float energy = 0.0f;
    };

    /// The pair at squared distance `r2`; nothing past the cutoff.
    Pair pair(float r2) const noexcept {
        if (!(r2 < cutoff * cutoff)) return {};
        const float s2 = sigma * sigma / r2, s6 = s2 * s2 * s2;
        return {.forceOverR = 24.0f * epsilon * s6 * (2.0f * s6 - 1.0f) / r2,
                .energy = 4.0f * epsilon * s6 * (s6 - 1.0f) - shift()};
    }

    /// U at the cutoff before the shift.
    float shift() const noexcept {
        const float s2 = sigma * sigma / (cutoff * cutoff), s6 = s2 * s2 * s2;
        return 4.0f * epsilon * s6 * (s6 - 1.0f);
    }
};

}
