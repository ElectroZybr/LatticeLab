#pragma once

#include <array>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>

#include <lattice-tools/Exception.hpp>

#include "ArrayView.hpp"

namespace Data {

/// Невладеющий N-мерный вид: форма и шаги в элементах; доступ к элементу без проверок, как у span.
template<class T, size_t Rank>
class TensorView {
    static_assert(Rank >= 1);
    using Error = Lattice::Exception<TensorView>;

public:
    using Shape = std::array<size_t, Rank>;

    TensorView(std::span<T> values, const Shape& shape)
        : data_(values.data()), shape_(shape), strides_(rowMajor(shape)) {
        if (values.size() != count(shape))
            throw Error("{} values do not fill a tensor of {}", values.size(), count(shape));
    }

    /// Число элементов формы; переполнение — исключение.
    static size_t count(const Shape& shape) {
        size_t total = 1;
        for (size_t extent : shape) {
            if (extent && total > std::numeric_limits<size_t>::max() / extent)
                throw Error("tensor shape exceeds the address space");
            total *= extent;
        }
        return total;
    }

    static Transfer::Layout layout(const Shape& shape) { return ArrayView<T>::layout(count(shape)); }

    static Shape rowMajor(const Shape& shape) noexcept {
        Shape strides{};
        size_t stride = 1;
        for (size_t axis = Rank; axis-- > 0;) {
            strides[axis] = stride;
            stride *= shape[axis];
        }
        return strides;
    }

    const Shape& shape() const noexcept { return shape_; }
    const Shape& strides() const noexcept { return strides_; }
    size_t extent(size_t axis) const noexcept { return shape_[axis]; }
    size_t size() const noexcept {
        size_t total = 1;
        for (size_t extent : shape_) total *= extent;
        return total;
    }

    bool contiguous() const noexcept { return strides_ == rowMajor(shape_) || size() == 0; }

    template<class... Index>
        requires(sizeof...(Index) == Rank)
    T& operator()(Index... index) const noexcept {
        const std::array<size_t, Rank> at{size_t(index)...};
        size_t offset = 0;
        for (size_t axis = 0; axis < Rank; ++axis) offset += at[axis] * strides_[axis];
        return data_[offset];
    }

    /// Индекс по первой оси: элемент для ранга 1, иначе вид ранга на 1 меньше.
    decltype(auto) operator[](size_t i) const noexcept {
        if constexpr (Rank == 1)
            return data_[i * strides_[0]];
        else {
            typename TensorView<T, Rank - 1>::Shape shape, strides;
            for (size_t axis = 1; axis < Rank; ++axis) {
                shape[axis - 1] = shape_[axis];
                strides[axis - 1] = strides_[axis];
            }
            return TensorView<T, Rank - 1>{data_ + i * strides_[0], shape, strides};
        }
    }

    /// `count` индексов от `begin` по оси `axis`, ранг тот же.
    TensorView slice(size_t axis, size_t begin, size_t count) const {
        if (axis >= Rank) throw Error("axis {} of a rank-{} tensor", axis, Rank);
        if (begin > shape_[axis] || count > shape_[axis] - begin)
            throw Error("slice [{}, {}) exceeds extent {}", begin, begin + count, shape_[axis]);
        auto shape = shape_;
        shape[axis] = count;
        return TensorView{count ? data_ + begin * strides_[axis] : data_, shape, strides_};
    }

    /// Все элементы одним span; только для непрерывного вида.
    std::span<T> values() const {
        if (!contiguous()) throw Error("a strided tensor slice has no contiguous values");
        return {data_, size()};
    }

private:
    TensorView(T* data, const Shape& shape, const Shape& strides) noexcept
        : data_(data), shape_(shape), strides_(strides) {}
    template<class, size_t>
    friend class TensorView;

    T* data_;
    Shape shape_, strides_;
};
}
