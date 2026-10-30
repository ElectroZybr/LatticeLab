#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>
#include <lattice-tools/Exception.hpp>

namespace Data {

/// Rows of variable length in one values array: row i is values[offsets[i], offsets[i + 1]).
/// offsets has rows + 1 entries, the first is 0 and the last is the number of values.
template<typename Type, typename Offset = uint32_t>
class CSR {
    using Error = Lattice::Exception<CSR>;

public:
    std::span<Type> get(size_t i) noexcept {
        return {values_.data() + offsets_[i], size_t(offsets_[i + 1] - offsets_[i])};
    }
    std::span<const Type> get(size_t i) const noexcept {
        return {values_.data() + offsets_[i], size_t(offsets_[i + 1] - offsets_[i])};
    }
    std::span<Type> operator[](size_t i) noexcept { return get(i); }
    std::span<const Type> operator[](size_t i) const noexcept { return get(i); }

    size_t size() const noexcept { return offsets_.empty() ? 0 : offsets_.size() - 1; }
    size_t valueCount() const noexcept { return values_.size(); }

    std::span<Offset> offsets() noexcept { return offsets_; }
    std::span<const Offset> offsets() const noexcept { return offsets_; }
    std::span<Type> values() noexcept { return values_; }
    std::span<const Type> values() const noexcept { return values_; }

    /// Room for `rows` rows and `values` values; offsets are zero until filled, e.g. by an
    /// exclusive scan of row lengths (Algorithms::Cpu::exclusiveScan) and values.size() last.
    void resize(size_t rows, size_t values) {
        if (values > std::numeric_limits<Offset>::max()) throw Error("{} values exceed the offset type", values);
        offsets_.assign(rows + 1, Offset{});
        values_.resize(values);
    }

    /// Rows of the given lengths: offsets are their prefix sums, values are value-initialized.
    /// A rejection leaves the rows as they were.
    void assign(std::span<const Offset> lengths) {
        std::vector<Offset> offsets(lengths.size() + 1);
        Offset total = 0;
        for (size_t i = 0; i < lengths.size(); ++i) {
            offsets[i] = total;
            if (lengths[i] > std::numeric_limits<Offset>::max() - total)
                throw Error("row lengths exceed the offset type");
            total += lengths[i];
        }
        offsets.back() = total;
        values_.assign(total, Type{});
        offsets_ = std::move(offsets);
    }

    void clear() {
        values_.clear();
        offsets_.clear();
    }

    size_t memoryBytes() const noexcept {
        return values_.capacity() * sizeof(Type) + offsets_.capacity() * sizeof(Offset);
    }

private:
    std::vector<Type> values_;
    std::vector<Offset> offsets_;
};
}
