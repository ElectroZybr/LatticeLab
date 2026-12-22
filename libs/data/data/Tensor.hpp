#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <lattice-tools/Exception.hpp>

#include "Buffer.hpp"
#include "Schema.hpp"

namespace Data {

/// Многочастный регулярный тензор (сетка) ранга `Rank` поверх `Data::Buffer`.
template<class T, size_t Rank>
class Tensor {
    static_assert(Rank >= 1 && Rank <= 4, "Tensor rank must be in [1, 4]");
    using Error = Lattice::Exception<Tensor>;

public:
    using ValueType = T;
    static constexpr size_t RankValue = Rank;

    Tensor(size_t parts, std::array<uint32_t, Rank> dims, Transfer::PoolLimits limits = {.buffers = 2},
           ResourceRole role = ResourceRole::State)
        : dims_(dims), elements_(computeElements(dims)), buffer_({.parts = parts,
                                                                  .bytes = ArraySchema<T>::bytes(elements_),
                                                                  .alignment = 64,
                                                                  .schema = ArraySchema<T>::schema() ^ uint64_t(Rank),
                                                                  .limits = limits,
                                                                  .role = role}) {}

    const std::array<uint32_t, Rank>& dims() const noexcept { return dims_; }
    uint32_t extent(size_t axis) const { return dims_.at(axis); }
    size_t elements() const noexcept { return elements_; }
    size_t parts() const noexcept { return buffer_.parts(); }

    Buffer& buffer() noexcept { return buffer_; }
    const Buffer& buffer() const noexcept { return buffer_; }
    uint64_t id() const noexcept { return buffer_.id(); }
    std::shared_ptr<const std::atomic<bool>> aliveToken() const noexcept { return buffer_.aliveToken(); }

    void close() { buffer_.close(); }
    bool idle() const { return buffer_.idle(); }

private:
    static size_t computeElements(const std::array<uint32_t, Rank>& dims) {
        size_t total = 1;
        for (uint32_t d : dims) {
            if (d == 0) throw Error("Tensor dimension must be >= 1");
            if (total > std::numeric_limits<size_t>::max() / d) throw Error("Tensor element count overflows size_t");
            total *= d;
        }
        return total;
    }

    std::array<uint32_t, Rank> dims_;
    size_t elements_;
    Buffer buffer_;
};

} // namespace Data
