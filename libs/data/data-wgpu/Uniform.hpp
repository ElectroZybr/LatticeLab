#pragma once

#include <cstdint>

#include <wgpu/Resources.hpp>

namespace Data::Wgpu {

/// GPU-представление `Data::Uniform<T>`: буфер версии и его логический размер.
template<class T>
class Uniform {
public:
    using Resource = T;
    using ReduceValue = T;
    Uniform(const ::Wgpu::Buffer& buffer, uint64_t size) : buffer_(&buffer), size_(size) {}
    const ::Wgpu::Buffer& buffer() const noexcept { return *buffer_; }
    uint64_t size() const noexcept { return size_; }

private:
    const ::Wgpu::Buffer* buffer_;
    uint64_t size_;
};

} // namespace Data::Wgpu
