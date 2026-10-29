#pragma once

#include <data/Array.hpp>
#include <data/ArrayInput.hpp>
#include <transferwgpu/Storage.hpp>

namespace Data::Wgpu {

/// Borrowed native buffer range. Its Array read/write lease must outlive GPU usage.
/// size_bytes is logical: allocation padding (including an empty array) is not data.
template<class T>
class ArrayView {
    using Buffer = std::conditional_t<std::is_const_v<T>, const ::Wgpu::Buffer, ::Wgpu::Buffer>;

public:
    ArrayView(Buffer& buffer, ::Transfer::Layout layout)
        : buffer_(&buffer), count_(::Data::ArrayView<T>::count(layout.bytes, layout.schema)) {
        if (layout.bytes > buffer.size()) throw Lattice::Exception<ArrayView>("array exceeds its GPU allocation");
    }
    Buffer& buffer() const noexcept { return *buffer_; }
    size_t size() const noexcept { return count_; }
    size_t size_bytes() const noexcept { return count_ * sizeof(T); }
    static constexpr size_t stride() noexcept { return sizeof(T); }

private:
    Buffer* buffer_;
    size_t count_;
};

template<class T>
struct ArrayAccess {
    using ReadView = ArrayView<const T>;
    using WriteView = ArrayView<T>;
    static ReadView read(const ::Transfer::ReadLease& lease) {
        return {::Transfer::Wgpu::buffer(lease), lease.storage().layout()};
    }
    static WriteView write(::Transfer::WriteLease& lease) {
        return {::Transfer::Wgpu::buffer(lease), lease.storage().layout()};
    }
};

template<class T>
using Array = ::Data::Array<T, ArrayAccess<T>>;
template<class T>
using ArrayInput = ::Data::ArrayInput<T, ArrayAccess<T>>;

}
