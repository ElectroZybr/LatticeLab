#pragma once

#include <algorithm>
#include <array>
#include <functional>
#include <span>
#include <vector>
#include <tasks/Team.hpp>
#include <algorithms/Blocks.hpp>
#include <lattice-tools/Exception.hpp>

namespace Algorithms::Cpu {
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

inline size_t blockCount(size_t n) { return n / Blocks::size + (n % Blocks::size != 0); }

/// kernel(block) for every block of n elements, blocks shared by the team's threads.
template<class Kernel>
void forBlocks(const Tasks::Team& team, size_t n, Kernel&& kernel) {
    team.pool().forPartitions(
        blockCount(n), team.threadsFor(n),
        [&](size_t first, size_t last) {
            for (size_t b = first; b < last; ++b) kernel(b, b * Blocks::size, std::min(n, (b + 1) * Blocks::size));
        },
        1);
}
}

/// op(identity, map(0), map(1), …, map(n-1)) in the Blocks grouping; `map(i)` reads element i.
template<class T, class Op, class Map>
T reduce(const Tasks::Team& team, size_t n, T identity, Op op, Map map) {
    if (n <= Blocks::size) return Detail::combine(0, n, identity, op, map);
    std::vector<T> partial(Detail::blockCount(n), identity);
    Detail::forBlocks(team, n, [&](size_t b, size_t begin, size_t end) {
        partial[b] = Detail::combine(begin, end, identity, op, map);
    });
    T total = identity;
    for (const T& value : partial) total = op(total, value);
    return total;
}

template<class T, class Op = std::plus<>>
T reduce(const Tasks::Team& team, std::span<const T> values, T identity = T{}, Op op = {}) {
    return reduce(team, values.size(), identity, op, [values](size_t i) { return values[i]; });
}

/// out[i] = op(identity, in[0], …, in[i - 1]) for exclusive, … in[i] for inclusive; returns
/// the total, equal to reduce of the same input. `out` may be `in`. Two passes: block totals
/// in the Blocks grouping, then each block in order from the total of the blocks before it;
/// for floating point the prefix at the end of a block may differ from the next block's start
/// by rounding.
template<bool Inclusive, class T, class Op>
T scan(const Tasks::Team& team, std::span<const T> in, std::span<T> out, T identity, Op op) {
    if (in.size() != out.size()) throw Error("scan of {} elements into {}", in.size(), out.size());
    const size_t n = in.size();
    auto sweep = [&](size_t begin, size_t end, T carry) {
        for (size_t i = begin; i < end; ++i) {
            const T value = in[i]; // read before an in-place write
            const T next = op(carry, value);
            out[i] = Inclusive ? next : carry;
            carry = next;
        }
    };
    auto total = [&](size_t begin, size_t end) {
        return Detail::combine(begin, end, identity, op, [&](size_t i) { return in[i]; });
    };
    if (n <= Blocks::size) {
        const T sum = total(0, n); // before an in-place sweep overwrites the input
        sweep(0, n, identity);
        return sum;
    }
    std::vector<T> carry(Detail::blockCount(n), identity);
    Detail::forBlocks(team, n, [&](size_t b, size_t begin, size_t end) { carry[b] = total(begin, end); });
    T sum = identity;
    for (T& value : carry) { // block totals → the total of the blocks before each one
        const T block = value;
        value = sum;
        sum = op(sum, block);
    }
    Detail::forBlocks(team, n, [&](size_t b, size_t begin, size_t end) { sweep(begin, end, carry[b]); });
    return sum;
}

template<class T, class Op = std::plus<>>
T inclusiveScan(const Tasks::Team& team, std::span<const T> in, std::span<T> out, T identity = T{}, Op op = {}) {
    return scan<true>(team, in, out, identity, op);
}

template<class T, class Op = std::plus<>>
T exclusiveScan(const Tasks::Team& team, std::span<const T> in, std::span<T> out, T identity = T{}, Op op = {}) {
    return scan<false>(team, in, out, identity, op);
}

template<class T>
void copy(const Tasks::Team& team, std::span<const T> from, std::span<T> to) {
    if (from.size() != to.size()) throw Error("copy of {} elements into {}", from.size(), to.size());
    team.forRows(from.size(), [&](size_t begin, size_t end) {
        std::copy(from.begin() + begin, from.begin() + end, to.begin() + begin);
    });
}
}
