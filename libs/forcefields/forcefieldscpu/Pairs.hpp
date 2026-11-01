#pragma once

#include <cstddef>
#include <span>

#include <boundaries/Space.hpp>
#include <forcefields/LennardJones.hpp>

namespace ForceFields::Cpu {

/// Columns of positions all pairs are taken from, and of forces of the rows that feel them.
struct Positions { std::span<const float> x, y, z; };
struct Forces { std::span<float> x, y, z; };

/**
 @brief Every pair, brute force: rows [begin, end) feel all rows of `positions`.

 Each row sums its own force, so ranges of rows run on threads of their own without
 sharing a write. Returns half the energy of the pairs of these rows: a pair is counted by
 both of its rows.
*/
double addPairForces(const LennardJones& potential, const Boundaries::Space& space, Positions positions, Forces forces,
                     size_t begin, size_t end);

}
