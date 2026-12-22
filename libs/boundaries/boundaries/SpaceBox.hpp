#pragma once

#include <cmath>
#include <cstdint>

#include <data/Uniform.hpp>
#include <geometry/Space.hpp>
#include <glm/glm.hpp>

namespace Boundaries {

/// 64-байтная WGSL-совместимая запись коробки пространства и периодических осей.
struct SpaceBox {
    glm::vec3 origin{0.0f};
    uint32_t _pad0 = 0;
    glm::vec3 size{0.0f};
    uint32_t _pad1 = 0;
    glm::vec3 inverse{0.0f};
    uint32_t _pad2 = 0;
    glm::uvec3 periodic{0u};
    uint32_t _pad3 = 0;

    static SpaceBox from(const Geometry::Space& space) noexcept {
        return {.origin = space.origin(),
                .size = space.size(),
                .inverse = space.inverseSize(),
                .periodic = glm::uvec3(space.periodic())};
    }

    void wrapDelta(float& dx, float& dy, float& dz) const noexcept {
        if (periodic.x) dx -= size.x * std::nearbyint(dx * inverse.x);
        if (periodic.y) dy -= size.y * std::nearbyint(dy * inverse.y);
        if (periodic.z) dz -= size.z * std::nearbyint(dz * inverse.z);
    }
};

static_assert(sizeof(SpaceBox) == 64 && Data::WgslUniformCompatible<SpaceBox>);

} // namespace Boundaries
