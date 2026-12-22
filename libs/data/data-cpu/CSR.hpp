#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>

#include <data/CSR.hpp>
#include <lattice-tools/Exception.hpp>

namespace Data::Cpu {

/// Невладеющий CPU-вид структуры `Data::CSR<Index, Value>` одной части.
template<class Index = uint32_t, class Value = uint32_t>
class CSR {
    using RawValue = std::remove_const_t<Value>;
    static constexpr bool ReadOnly = std::is_const_v<Value>;
    using Byte = std::conditional_t<ReadOnly, const std::byte, std::byte>;
    using Error = Lattice::Exception<CSR>;
    using Header = typename Data::CSR<Index, RawValue>::Header;

public:
    using Resource = Data::CSR<Index, RawValue>;
    CSR() = default;
    CSR(Byte* data, size_t bytes, uint32_t maxRows, uint32_t maxNnz)
        : data_(data), bytes_(bytes), maxRows_(maxRows), maxNnz_(maxNnz),
          valuesOffset_(Data::CSR<Index, RawValue>::valuesOffset(maxRows)) {
        const uint64_t required = Data::CSR<Index, RawValue>::layoutBytes(maxRows, maxNnz);
        if (bytes_ < required) throw Error("CSR buffer too small: {} < {} bytes", bytes_, required);
    }

    Header header() const {
        if (!data_) throw Error("CSR view is null");
        Header h;
        std::memcpy(&h, data_, sizeof(h));
        return h;
    }
    uint32_t rows() const { return header().rows; }
    uint32_t nnz() const { return header().nnz; }
    uint32_t maxRows() const noexcept { return maxRows_; }
    uint32_t maxNnz() const noexcept { return maxNnz_; }

    std::span<const Index> offsets() const {
        const auto h = header();
        if (h.rows > maxRows_) throw Error("CSR header rows {} exceed maxRows {}", h.rows, maxRows_);
        return {reinterpret_cast<const Index*>(data_ + sizeof(Header)), size_t(h.rows) + 1};
    }
    std::span<const RawValue> values() const {
        const auto h = header();
        if (h.nnz > maxNnz_) throw Error("CSR header nnz {} exceed maxNnz {}", h.nnz, maxNnz_);
        return {reinterpret_cast<const RawValue*>(data_ + valuesOffset_), h.nnz};
    }
    std::span<const RawValue> row(size_t r) const {
        const auto h = header();
        if (h.rows > maxRows_ || h.nnz > maxNnz_)
            throw Error("CSR header ({}/{}) exceeds limits ({}/{})", h.rows, h.nnz, maxRows_, maxNnz_);
        if (r >= h.rows) throw Error("CSR row {} out of range ({})", r, h.rows);
        const auto* off = reinterpret_cast<const Index*>(data_ + sizeof(Header));
        const Index start = off[r];
        const Index end = off[r + 1];
        if (start > end || end > h.nnz)
            throw Error("CSR row {} range [{}, {}) invalid for nnz {}", r, start, end, h.nnz);
        const auto* val = reinterpret_cast<const RawValue*>(data_ + valuesOffset_);
        return {val + start, size_t(end - start)};
    }

    void build(std::span<const Index> offsets, std::span<const RawValue> values)
        requires(!ReadOnly)
    {
        if (!data_) throw Error("CSR view is null");
        if (offsets.empty() || offsets.size() - 1 > maxRows_)
            throw Error("CSR offsets size {} exceeds maxRows + 1 ({})", offsets.size(), maxRows_ + 1);
        if (values.size() > maxNnz_) throw Error("CSR nnz {} exceeds maxNnz {}", values.size(), maxNnz_);
        if (offsets.front() != 0) throw Error("CSR offsets[0] must be 0 (got {})", offsets.front());
        for (size_t i = 0; i + 1 < offsets.size(); ++i) {
            if (offsets[i] > offsets[i + 1])
                throw Error("CSR offsets not monotonic at {}: {} > {}", i, offsets[i], offsets[i + 1]);
        }
        if (offsets.back() != values.size())
            throw Error("CSR offsets.back() {} does not match values.size() {}", offsets.back(), values.size());
        const Header h{uint32_t(offsets.size() - 1), uint32_t(values.size()), valuesOffset_};
        std::memcpy(data_, &h, sizeof(h));
        std::memcpy(data_ + sizeof(Header), offsets.data(), offsets.size_bytes());
        if (!values.empty()) std::memcpy(data_ + valuesOffset_, values.data(), values.size_bytes());
    }

private:
    Byte* data_ = nullptr;
    size_t bytes_ = 0;
    uint32_t maxRows_ = 0;
    uint32_t maxNnz_ = 0;
    uint64_t valuesOffset_ = 0;
};

} // namespace Data::Cpu
