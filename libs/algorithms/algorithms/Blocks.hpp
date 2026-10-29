#pragma once

#include <cstddef>

namespace Algorithms {

/// The grouping a result depends on, the same in every backend: elements are taken in
/// blocks of `size`, a block is combined as `parts` contiguous parts joined in order, and
/// blocks are joined in order. A result therefore does not depend on how the blocks are
/// distributed, also for floating point. `op` must be associative and `identity` its
/// identity element; operand order is kept, so `op` need not be commutative.
struct Blocks {
    static constexpr size_t parts = 8;
    size_t size = 4096;
};
}
