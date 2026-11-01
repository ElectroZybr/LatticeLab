#pragma once

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

#include <boundariescpu/Domain.hpp>
#include <particledynamics/ParticleStorage.hpp>

namespace ClassicMD {

/// `count` atoms at random places of the region at least `margin` from its walls and
/// `spacing` from each other (0 — no check; pair forces blow up atoms placed too close),
/// with random velocities up to `speed` and unit mass.
inline void fillRegion(ParticleDynamics::ParticleStorage& atoms, const Boundaries::Cpu::Domain& domain, size_t count,
                       float margin, float speed, float spacing = 0.0f, uint32_t seed = 1) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f), velocity(-speed, speed);
    const auto& space = domain.space();
    std::vector<glm::vec3> placedAt;
    const auto crowded = [&](glm::vec3 p) {
        return std::ranges::any_of(placedAt, [&](glm::vec3 other) {
            const glm::vec3 d = space.minimumImage(p - other);
            return glm::dot(d, d) < spacing * spacing;
        });
    };
    for (size_t placed = 0, tries = 0; placed < count && tries < count * 100; ++tries) {
        const glm::vec3 p = space.origin() + glm::vec3(unit(random), unit(random), unit(random)) * space.size();
        if (domain.geometry().distance(p) < margin) continue;
        if (spacing > 0.0f) {
            if (crowded(p)) continue;
            placedAt.push_back(p);
        }
        const size_t i = atoms.add(p, {velocity(random), velocity(random), velocity(random)});
        atoms.at<InvMass>(i) = 1.0f;
        ++placed;
    }
}

}
