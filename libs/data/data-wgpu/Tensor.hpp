#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <data/Tensor.hpp>
#include <lattice-tools/Exception.hpp>
#include <wgpu/Resources.hpp>

namespace Data::Wgpu {

/// Невладеющий GPU-вид регулярного тензора `Data::Tensor<T, Rank>` одной части.
template<class T, size_t Rank>
class Tensor {
    using Error = Lattice::Exception<Tensor>;

public:
    using Resource = Data::Tensor<std::remove_const_t<T>, Rank>;
    using ReduceValue = std::remove_const_t<T>;
    Tensor(const ::Wgpu::Buffer& buffer, std::array<uint32_t, Rank> dims)
        : buffer_(&buffer), dims_(dims), elements_(1) {
        uint64_t n = 1;
        for (uint32_t d : dims_) {
            if (d > 0 && n > std::numeric_limits<uint64_t>::max() / d)
                throw Error("tensor dimensions overflow uint64_t");
            n *= d;
        }
        if (n > std::numeric_limits<size_t>::max() || n > std::numeric_limits<uint64_t>::max() / sizeof(T))
            throw Error("tensor byte size overflows uint64_t");
        elements_ = size_t(n);
        if (buffer_->size() < size_bytes())
            throw Error("tensor GPU buffer too small: {} < {} bytes", buffer_->size(), size_bytes());
    }

    const ::Wgpu::Buffer& buffer() const noexcept { return *buffer_; }
    const std::array<uint32_t, Rank>& dims() const noexcept { return dims_; }
    uint32_t extent(size_t axis) const { return dims_.at(axis); }
    size_t size() const noexcept { return elements_; }
    uint64_t size_bytes() const noexcept { return uint64_t(elements_) * sizeof(T); }

private:
    const ::Wgpu::Buffer* buffer_;
    std::array<uint32_t, Rank> dims_;
    size_t elements_;
};

} // namespace Data::Wgpu
