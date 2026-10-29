#pragma once

#include <cstdint>
#include <Lattice/tools/Exception.hpp>

namespace Parallel {

/// Logical records, never byte ranges or memory domains. Unknown selections overlap
/// conservatively; their concrete indexing must be resolved before native execution.
class Region {
    using Error = Lattice::Exception<Region>;

public:
    static Region whole(uint64_t extent) { return range(extent, 0, extent); }
    static Region range(uint64_t extent, uint64_t offset, uint64_t count) {
        if (offset > extent || count > extent - offset) throw Error("region exceeds logical extent");
        return Region{extent, offset, count, true};
    }
    static Region unknown(uint64_t extent) { return Region{extent, 0, extent, false}; }
    uint64_t extent() const noexcept { return extent_; }
    uint64_t offset() const noexcept { return offset_; }
    uint64_t size() const noexcept { return size_; }
    bool contiguous() const noexcept { return contiguous_; }
    bool isWhole() const noexcept { return contiguous_ && offset_ == 0 && size_ == extent_; }
    bool overlaps(const Region& other) const noexcept {
        if (!size_ || !other.size_) return false;
        if (!contiguous_ || !other.contiguous_ || extent_ != other.extent_) return true;
        return offset_ < other.offset_ + other.size_ && other.offset_ < offset_ + size_;
    }

private:
    Region(uint64_t extent, uint64_t offset, uint64_t size, bool contiguous)
        : extent_(extent), offset_(offset), size_(size), contiguous_(contiguous) {}
    uint64_t extent_, offset_, size_;
    bool contiguous_;
};
}
