#pragma once

#include <type_traits>

#include <data/ArrayView.hpp>
#include <transfer/Types.hpp>
#include <wgpu/Types.hpp>

namespace Data::Wgpu {

/// Участок буфера GPU одной версии; версия должна жить, пока её использует GPU.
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

} // namespace Data::Wgpu
