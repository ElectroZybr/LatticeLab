#pragma once

#include <type_traits>

#include <data/Schema.hpp>
#include <transfer/Types.hpp>
#include <wgpu/Types.hpp>

namespace Data {
template<class T>
class Array;
}

namespace Data::Wgpu {

/// Участок буфера GPU одной версии; версия должна жить, пока её использует GPU.
template<class T>
class Array {
    using Buffer = std::conditional_t<std::is_const_v<T>, const ::Wgpu::Buffer, ::Wgpu::Buffer>;

public:
    using Resource = Data::Array<std::remove_const_t<T>>;
    using ReduceValue = std::remove_const_t<T>;
    Array(Buffer& buffer, ::Transfer::Layout layout)
        : buffer_(&buffer), count_(Data::ArraySchema<T>::count(layout.bytes, layout.schema)) {
        if (layout.bytes > buffer.size()) throw Lattice::Exception<Array>("array exceeds its GPU allocation");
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
