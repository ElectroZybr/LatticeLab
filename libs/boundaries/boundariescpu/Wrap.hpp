#pragma once

#include <cmath>
#include <cstddef>
#include <span>

#include <geometry/Space.hpp>

namespace Boundaries::Cpu {

/// Wrap the positions of the rows into the box along periodic axes: one pass per periodic axis
/// over its column. Pieces of rows run in parallel.
inline void wrapPositions(const Geometry::Space& space, std::span<float> x, std::span<float> y, std::span<float> z) {
    std::span<float> columns[3] = {x, y, z};
    const glm::vec3 origin = space.origin(), size = space.size(), inverse = space.inverseSize();
    for (int axis = 0; axis < 3; ++axis) {
        if (!space.periodic()[axis]) continue;
        const float o = origin[axis], l = size[axis], k = inverse[axis];
        for (float& value : columns[axis]) {
            float wrapped = (value - o) - l * std::floor((value - o) * k);
            if (wrapped >= l) wrapped -= l;
            value = o + wrapped;
        }
    }
}

}
