#pragma once

#include <array>
#include <cstddef>
#include <span>

#include "Array.hpp"
#include "TensorView.hpp"

namespace Data {

/// Владеющий тензор фиксированной формы поверх Array; форма не в байтах — читатель доставленной версии задаёт её сам.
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
        void releaseAfter(const ::Async::Completion& consumed) { read_.releaseAfter(consumed); }

    private:
        Read(typename Elements::Read read, const Shape& shape) : read_(std::move(read)), shape_(shape) {
            TensorView<const T, Rank>{read_.values(), shape_}; // версия другого размера — отказ
        }
        typename Elements::Read read_;
        Shape shape_;
        friend class Tensor;
    };

    class Write {
    public:
        /// Записать все элементы: старое содержимое не определено.
        TensorView<T, Rank> view() & { return {write_.values(), shape_}; }
        TensorView<T, Rank> view() && = delete;
        ::Transfer::Snapshot publish(::Transfer::Changes changes = ::Transfer::Changes::full(),
                                     ::Async::Completion produced = {}) {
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
    ::Async::Completion whenWritable() const { return elements_.whenWritable(); }
    void close() { elements_.close(); }
    ::Transfer::Source& source() noexcept { return elements_.source(); }
    const ::Transfer::Source& source() const noexcept { return elements_.source(); }

private:
    Shape shape_;
    Elements elements_;
};

}
