#pragma once

#include <array>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>

#include "Array.hpp"

namespace Data {

/// Borrowed N-dimensional view: shape and strides in elements over memory owned elsewhere.
/// Made row-major from contiguous values; slices keep the strides of their parent.
/// Element access is unchecked like std::span; slices and construction are checked.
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

    /// Element count of a shape; overflow is rejected.
    static size_t count(const Shape& shape) {
        size_t total = 1;
        for (size_t extent : shape) {
            if (extent && total > std::numeric_limits<size_t>::max() / extent)
                throw Error("tensor shape exceeds the address space");
            total *= extent;
        }
        return total;
    }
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

    /// Index along the first axis: an element for rank 1, a view of rank − 1 otherwise.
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

    /// `count` indices from `begin` along `axis`, same rank.
    TensorView slice(size_t axis, size_t begin, size_t count) const {
        if (axis >= Rank) throw Error("axis {} of a rank-{} tensor", axis, Rank);
        if (begin > shape_[axis] || count > shape_[axis] - begin)
            throw Error("slice [{}, {}) exceeds extent {}", begin, begin + count, shape_[axis]);
        auto shape = shape_;
        shape[axis] = count;
        return TensorView{count ? data_ + begin * strides_[axis] : data_, shape, strides_};
    }

    /// All elements as a span; only for a contiguous view.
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

/// A fixed-shape tensor resource: an Array of all elements in row-major order plus its
/// shape. Versions, pools and delivery are those of the Array; the shape is not part of the
/// bytes, so a reader of a delivered lease supplies it (Read{lease, shape}).
template<class T, size_t Rank>
class Tensor {
public:
    using Shape = typename TensorView<T, Rank>::Shape;
    using Elements = Array<T>;

    class Read {
    public:
        Read(::Transfer::ReadLease lease, const Shape& shape)
            : Read(typename Elements::Read{std::move(lease)}, shape) {}
        TensorView<const T, Rank> view() const& { return {read_.values(), shape_}; }
        TensorView<const T, Rank> view() const&& = delete;
        ::Transfer::Stamp stamp() const { return read_.stamp(); }
        ::Transfer::Snapshot snapshot() const { return read_.snapshot(); }
        ::Transfer::DomainId domain() const { return read_.domain(); }
        void releaseAfter(const ::Transfer::Completion& consumed) { read_.releaseAfter(consumed); }

    private:
        Read(typename Elements::Read read, const Shape& shape) : read_(std::move(read)), shape_(shape) {
            TensorView<const T, Rank>{read_.values(), shape_}; // reject a lease of another size
        }
        typename Elements::Read read_;
        Shape shape_;
        friend class Tensor;
    };

    class Write {
    public:
        /// Every element must be written; old contents are unspecified.
        TensorView<T, Rank> view() & { return {write_.values(), shape_}; }
        TensorView<T, Rank> view() && = delete;
        ::Transfer::Snapshot publish(::Transfer::Changes changes = ::Transfer::Changes::full(),
                                     ::Transfer::Completion produced = {}) {
            return write_.publish(std::move(changes), std::move(produced));
        }

    private:
        Write(typename Elements::Write write, const Shape& shape) : write_(std::move(write)), shape_(shape) {}
        typename Elements::Write write_;
        Shape shape_;
        friend class Tensor;
    };

    Tensor(::Transfer::DatasetId dataset, ::Transfer::StorageProviderAPI& provider, const Shape& shape,
           ::Transfer::PoolLimits limits = {})
        : shape_(shape), elements_(dataset, provider, TensorView<T, Rank>::count(shape), limits) {}

    const Shape& shape() const noexcept { return shape_; }
    size_t size() const noexcept { return elements_.size(); }
    ::Transfer::Layout layout() const noexcept { return elements_.layout(); }

    std::optional<Write> tryWrite() {
        if (auto write = elements_.tryWrite()) return Write{std::move(*write), shape_};
        return {};
    }
    std::optional<Read> tryRead() const {
        if (auto read = elements_.tryRead()) return Read{std::move(*read), shape_};
        return {};
    }
    ::Transfer::Completion whenWritable() const { return elements_.whenWritable(); }
    void close() { elements_.close(); }
    ::Transfer::Source& source() noexcept { return elements_.source(); }
    const ::Transfer::Source& source() const noexcept { return elements_.source(); }

private:
    Shape shape_;
    Elements elements_;
};
}
