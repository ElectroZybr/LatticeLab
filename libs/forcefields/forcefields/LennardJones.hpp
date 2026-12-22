#pragma once

namespace ForceFields {

/// Lennard-Jones: U(r) = 4ε((σ/r)¹² − (σ/r)⁶) − U(cutoff) for r < cutoff, else 0. Shifted
/// to zero at the cutoff, so the energy has no jump there; the force has a small one.
struct LennardJones {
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
        if (r2 >= cutoff * cutoff) return {};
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
