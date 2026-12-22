#pragma once

#include <cmath>
#include <cstddef>
#include <span>

#include <boundaries/Signature.hpp>
#include <compute-cpu/Pass.hpp>
#include <geometry/Space.hpp>

namespace Boundaries::Cpu {

/// Wrap the positions of the rows into the box along periodic axes: one pass per periodic axis
/// over its column. Pieces of rows run in parallel.
inline void wrapPositions(const SpaceBox& space, std::span<float> x, std::span<float> y, std::span<float> z) {
    std::span<float> columns[3] = {x, y, z};
    for (int axis = 0; axis < 3; ++axis) {
        if (!space.periodic[axis]) continue;
        const float o = space.origin[axis], l = space.size[axis], k = space.inverse[axis];
        for (float& value : columns[axis]) {
            float wrapped = (value - o) - l * std::floor((value - o) * k);
            if (wrapped >= l) wrapped -= l;
            value = o + wrapped;
        }
    }
}

inline void wrapPositions(const Geometry::Space& space, std::span<float> x, std::span<float> y, std::span<float> z) {
    wrapPositions(SpaceBox::from(space), x, y, z);
}

inline void wrapScalar(Compute::CpuPass& pass, Data::Cpu::Field<Pos>& pos, const SpaceBox& space) {
    if (!space.periodic.x && !space.periodic.y && !space.periodic.z) return;
    const size_t begin = pass.begin(), count = pass.end() - begin;
    wrapPositions(space, pos.column(0).subspan(begin, count), pos.column(1).subspan(begin, count),
                  pos.column(2).subspan(begin, count));
}

} // namespace Boundaries::Cpu
