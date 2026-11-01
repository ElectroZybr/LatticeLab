#pragma once

#include <cmath>
#include <cstddef>
#include <span>

#include <boundaries/ParticleLayout.hpp>
#include <boundaries/Space.hpp>
#include <lattice-tools/Exception.hpp>
#include <data/SoA.hpp>

namespace Boundaries::Cpu {

/// Wrap the positions of rows [begin, end) into the box along periodic axes: one pass per
/// periodic axis over its column. Partitions run in parallel.
inline void wrapPositions(const Space& space, Data::SoA& particles, const ParticleLayout& layout, size_t begin,
                          size_t end) {
    if (begin > end || end > particles.size())
        throw Lattice::Exception<Space>("wrap: rows [{}, {}) of a table with {}", begin, end, particles.size());
    const std::string* names[3] = {&layout.x, &layout.y, &layout.z};
    const glm::vec3 origin = space.origin(), size = space.size(), inverse = space.inverseSize();
    for (int axis = 0; axis < 3; ++axis) {
        if (!space.periodic()[axis]) continue;
        const float o = origin[axis], l = size[axis], k = inverse[axis];
        for (float& value : particles.span<float>(*names[axis]).subspan(begin, end - begin)) {
            float wrapped = (value - o) - l * std::floor((value - o) * k);
            if (wrapped >= l) wrapped -= l;
            value = o + wrapped;
        }
    }
}

/// The same over columns of the rows to wrap.
inline void wrapPositions(const Space& space, std::span<float> x, std::span<float> y, std::span<float> z) {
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

inline void wrapPositions(const Space& space, Data::SoA& particles, const ParticleLayout& layout, size_t rows) {
    wrapPositions(space, particles, layout, 0, rows);
}

}
