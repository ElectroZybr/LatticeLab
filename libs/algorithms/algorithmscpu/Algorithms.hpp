#pragma once

#include <algorithm>
#include <array>
#include <span>
#include <vector>
#include <tasks/Pool.hpp>
#include <algorithms/Blocks.hpp>
#include <lattice-tools/Exception.hpp>

namespace Algorithms::Cpu {
using Algorithms::Blocks;
using Error = Lattice::Exception<Blocks>;

namespace Detail {
/// op over map(begin..end) as Blocks::parts contiguous parts, computed side by side:
/// independent chains instead of one.
template<class T, class Op, class Map>
T combine(size_t begin, size_t end, const T& identity, Op& op, Map&& map) {
    constexpr size_t Lanes = Blocks::parts;
    const size_t part = (end - begin) / Lanes;
    T sum = identity;
    if (part) {
        std::array<T, Lanes> lane;
        lane.fill(identity);
        for (size_t i = 0; i < part; ++i)
            for (size_t k = 0; k < Lanes; ++k) lane[k] = op(lane[k], map(begin + k * part + i));
        for (const T& value : lane) sum = op(sum, value);
    }
    for (size_t i = begin + Lanes * part; i < end; ++i) sum = op(sum, map(i));
    return sum;
}

inline size_t blockCount(size_t n, Blocks blocks) {
    if (!blocks.size) throw Error("block size must be positive");
    return n / blocks.size + (n % blocks.size != 0);
}
}

/// op(identity, map(0), map(1), …, map(n-1)) in a fixed grouping. `map(i)` reads element i.
template<class T, class Op, class Map>
T reduce(Tasks::Pool& pool, size_t workers, size_t n, T identity, Op op, Map map, Blocks blocks = {}) {
    const size_t count = Detail::blockCount(n, blocks);
    if (count <= 1) return Detail::combine(0, n, identity, op, map);
    std::vector<T> partial(count, identity);
    pool.forPartitions(
        count, workers,
        [&](size_t first, size_t last) {
            for (size_t b = first; b < last; ++b)
                partial[b] = Detail::combine(b * blocks.size, std::min(n, (b + 1) * blocks.size), identity, op, map);
        },
        1);
    T total = identity;
    for (const T& value : partial) total = op(total, value);
    return total;
}

template<class T, class Op>
T reduce(Tasks::Pool& pool, size_t workers, std::span<const T> values, T identity, Op op, Blocks blocks = {}) {
    return reduce(pool, workers, values.size(), identity, op, [values](size_t i) { return values[i]; }, blocks);
}

/// out[i] = op(identity, in[0], …, in[i - 1]) for exclusive, … in[i] for inclusive; returns
/// the total of all elements, equal to reduce of the same input. `out` may be `in` (in
/// place). Two passes: block totals in the Blocks grouping, then each block in order from
/// the total of the blocks before it. For floating point the prefix at the end of a block may
/// differ from the next block's start by rounding: the two use different groupings.
template<bool Inclusive, class T, class Op>
T scan(Tasks::Pool& pool, size_t workers, std::span<const T> in, std::span<T> out, T identity, Op op,
       Blocks blocks = {}) {
    if (in.size() != out.size()) throw Error("scan of {} elements into {}", in.size(), out.size());
    const size_t n = in.size(), count = Detail::blockCount(n, blocks);
    auto sweep = [&](size_t begin, size_t end, T carry) {
        for (size_t i = begin; i < end; ++i) {
            const T value = in[i]; // read before an in-place write
            const T next = op(carry, value);
            out[i] = Inclusive ? next : carry;
            carry = next;
        }
        return carry;
    };
    auto blockTotal = [&](size_t b) {
        return Detail::combine(b * blocks.size, std::min(n, (b + 1) * blocks.size), identity, op,
                               [&](size_t i) { return in[i]; });
    };
    if (count <= 1) {
        const T total = blockTotal(0); // before an in-place sweep overwrites the input
        sweep(0, n, identity);
        return total;
    }
    std::vector<T> carry(count, identity);
    pool.forPartitions(
        count, workers,
        [&](size_t first, size_t last) {
            for (size_t b = first; b < last; ++b) carry[b] = blockTotal(b);
        },
        1);
    T total = identity;
    for (T& value : carry) { // block totals → the total of the blocks before each one
        const T sum = value;
        value = total;
        total = op(total, sum);
    }
    pool.forPartitions(
        count, workers,
        [&](size_t first, size_t last) {
            for (size_t b = first; b < last; ++b) sweep(b * blocks.size, std::min(n, (b + 1) * blocks.size), carry[b]);
        },
        1);
    return total;
}

template<class T, class Op>
T inclusiveScan(Tasks::Pool& pool, size_t workers, std::span<const T> in, std::span<T> out, T identity, Op op,
                Blocks blocks = {}) {
    return scan<true>(pool, workers, in, out, identity, op, blocks);
}

template<class T, class Op>
T exclusiveScan(Tasks::Pool& pool, size_t workers, std::span<const T> in, std::span<T> out, T identity, Op op,
                Blocks blocks = {}) {
    return scan<false>(pool, workers, in, out, identity, op, blocks);
}
}
