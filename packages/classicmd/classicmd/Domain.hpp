#pragma once

#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>
#include <string>

#include <boundaries/Shape.hpp>
#include <boundaries/Space.hpp>
#include <boundariescpu/Geometry.hpp>
#include <particledynamics/ParticleStorage.hpp>

namespace ClassicMD {

/// The region of a simulation: the box it lives in (origin, size, periodic axes) and the
/// SDF shape of its vessel, with the text it was written as (Boundaries::parseShape).
/// `version` grows with every change, so readers (the walls, the rendering) rebuild what
/// they made from it.
class Domain final {
public:
    Domain(Boundaries::Space box, const Boundaries::Shape& shape, std::string text = {})
        : origin(box.origin()), size(box.size()), shape(std::move(text)), space_(box), geometry_(shape) {}

    /// The box and the shape as params show them; change them with setBox(), setShape().
    glm::vec3 origin;
    glm::vec3 size;
    std::string shape;

    void setBox(glm::vec3 newOrigin, glm::vec3 newSize) {
        origin = newOrigin;
        size = newSize;
        space_ = Boundaries::Space(origin, size, space_.periodic());
        ++version_;
    }

    void setShape(const Boundaries::Shape& value, std::string text = {}) {
        geometry_ = Boundaries::Cpu::Geometry(value);
        shape = std::move(text);
        ++version_;
    }

    const Boundaries::Space& space() const noexcept { return space_; }
    const Boundaries::Cpu::Geometry& geometry() const noexcept { return geometry_; }
    uint64_t version() const noexcept { return version_; }

private:
    Boundaries::Space space_;
    Boundaries::Cpu::Geometry geometry_;
    uint64_t version_ = 1;
};

/// `count` atoms at random places of the region at least `margin` from its walls and
/// `spacing` from each other (0 — no check; pair forces blow up atoms placed too close),
/// with random velocities up to `speed` and unit mass.
inline void fillRegion(ParticleDynamics::ParticleStorage& atoms, const Domain& domain, size_t count, float margin,
                       float speed, float spacing = 0.0f, uint32_t seed = 1) {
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
