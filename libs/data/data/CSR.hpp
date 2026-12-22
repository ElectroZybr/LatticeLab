#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

#include <lattice-tools/Exception.hpp>

#include "Buffer.hpp"
#include "Schema.hpp"

namespace Data {

/// Разрежённая структура Compressed Sparse Row (списки соседей, графы) поверх `Data::Buffer`.
/// Раскладка буфера одной части: `Header` (16 B) → `offsets[maxRows + 1]` → padding до 64 B → `values[maxNnz]`.
template<class Index = uint32_t, class Value = uint32_t>
class CSR {
    static_assert(std::is_unsigned_v<Index> && std::is_integral_v<Index>, "CSR Index must be an unsigned integer");
    static_assert(std::is_trivially_copyable_v<Value> && std::is_standard_layout_v<Value>);
    using Error = Lattice::Exception<CSR>;

public:
    using IndexType = Index;
    using ValueType = Value;

    struct Header {
        uint32_t rows = 0;
        uint32_t nnz = 0;
        uint64_t valuesOffsetBytes = 0;
    };
    static_assert(sizeof(Header) == 16);

    static constexpr uint64_t alignUp(uint64_t value, uint64_t alignment) noexcept {
        return (value + alignment - 1) & ~(alignment - 1);
    }

    static uint64_t valuesOffset(uint32_t maxRows) {
        const uint64_t offsetsBytes = (uint64_t(maxRows) + 1) * sizeof(Index);
        return alignUp(sizeof(Header) + offsetsBytes, 64);
    }

    static uint64_t layoutBytes(uint32_t maxRows, uint32_t maxNnz) {
        const uint64_t valOff = valuesOffset(maxRows);
        const uint64_t valBytes = uint64_t(maxNnz) * sizeof(Value);
        if (valBytes > std::numeric_limits<uint64_t>::max() - valOff) throw Error("CSR layout overflows uint64_t");
        return alignUp(valOff + valBytes, 64);
    }

    CSR(size_t parts, uint32_t maxRows, uint32_t maxNnz, Transfer::PoolLimits limits = {.buffers = 2},
        ResourceRole role = ResourceRole::Transient)
        : maxRows_(maxRows), maxNnz_(maxNnz), valuesOffset_(valuesOffset(maxRows)),
          buffer_({.parts = parts,
                   .bytes = layoutBytes(maxRows, maxNnz),
                   .alignment = 64,
                   .schema = ArraySchema<Index>::schema() ^ (ArraySchema<Value>::schema() * 0x100000001b3ull),
                   .limits = limits,
                   .role = role}) {}

    uint32_t maxRows() const noexcept { return maxRows_; }
    uint32_t maxNnz() const noexcept { return maxNnz_; }
    uint64_t valuesOffsetBytes() const noexcept { return valuesOffset_; }
    size_t parts() const noexcept { return buffer_.parts(); }

    Buffer& buffer() noexcept { return buffer_; }
    const Buffer& buffer() const noexcept { return buffer_; }
    uint64_t id() const noexcept { return buffer_.id(); }
    std::shared_ptr<const std::atomic<bool>> aliveToken() const noexcept { return buffer_.aliveToken(); }

    void close() { buffer_.close(); }
    bool idle() const { return buffer_.idle(); }

private:
    uint32_t maxRows_;
    uint32_t maxNnz_;
    uint64_t valuesOffset_;
    Buffer buffer_;
};

} // namespace Data
