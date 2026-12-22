#pragma once

#include <cstdint>
#include <type_traits>

#include <data/CSR.hpp>
#include <lattice-tools/Exception.hpp>
#include <wgpu/Resources.hpp>

namespace Data::Wgpu {

/// Невладеющий GPU-вид структуры `Data::CSR<Index, Value>` одной части.
template<class Index = uint32_t, class Value = uint32_t>
class CSR {
    using RawValue = std::remove_const_t<Value>;

public:
    using Resource = Data::CSR<Index, RawValue>;
    CSR(const ::Wgpu::Buffer& buffer, uint32_t maxRows, uint32_t maxNnz)
        : buffer_(&buffer), maxRows_(maxRows), maxNnz_(maxNnz),
          valuesOffset_(Data::CSR<Index, RawValue>::valuesOffset(maxRows)) {
        const uint64_t required = Data::CSR<Index, RawValue>::layoutBytes(maxRows, maxNnz);
        if (buffer_->size() < required)
            throw Lattice::Exception<CSR>("CSR GPU buffer too small: {} < {} bytes", buffer_->size(), required);
    }

    const ::Wgpu::Buffer& buffer() const noexcept { return *buffer_; }
    uint32_t maxRows() const noexcept { return maxRows_; }
    uint32_t maxNnz() const noexcept { return maxNnz_; }
    uint64_t valuesOffsetBytes() const noexcept { return valuesOffset_; }
    uint64_t size() const noexcept { return buffer_->size(); }

private:
    const ::Wgpu::Buffer* buffer_;
    uint32_t maxRows_;
    uint32_t maxNnz_;
    uint64_t valuesOffset_;
};

} // namespace Data::Wgpu
