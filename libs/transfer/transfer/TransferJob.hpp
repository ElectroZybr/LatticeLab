#pragma once

#include "Snapshot.hpp"
#include <optional>

namespace Transfer {
enum class TransferMode { Full, Delta };

// Owned by the accepting backend until physical quiescence. Only its owner writes
// destination; a delta starts by preserving the complete base in that destination.
class TransferJob {
public:
    /// With a projection the destination holds its parts packed: ranges stay in source
    /// coordinates, each inside a part, and land at place(range).
    TransferJob(Snapshot source, Candidate destination, TransferMode mode, RangeSet ranges,
                std::optional<Snapshot> base = {}, std::optional<Projection> projection = {});
    TransferJob(TransferJob&&) noexcept = default;
    TransferJob& operator=(TransferJob&&) noexcept = default;
    const Snapshot& source() const { return source_; }
    Candidate& destination() { return destination_; }
    const std::optional<Snapshot>& base() const { return base_; }
    TransferMode mode() const { return mode_; }
    const RangeSet& ranges() const { return ranges_; }
    const std::optional<Projection>& projection() const { return projection_; }
    /// Where a source range of the job lands in the destination.
    std::uint64_t place(ByteRange range) const { return projection_ ? projection_->place(range) : range.offset; }

private:
    Snapshot source_;
    Candidate destination_;
    TransferMode mode_;
    RangeSet ranges_;
    std::optional<Snapshot> base_;
    std::optional<Projection> projection_;
};
}
