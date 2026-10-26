#pragma once

#include "Snapshot.hpp"
#include <optional>

namespace Transfer {
enum class TransferMode { Full, Delta };

// Owned by the accepting backend until physical quiescence. Only its owner writes
// destination; a delta starts by preserving the complete base in that destination.
class TransferJob {
public:
    TransferJob(Snapshot source, Candidate destination, TransferMode mode, RangeSet ranges,
                std::optional<Snapshot> base = {});
    TransferJob(TransferJob&&) noexcept = default;
    TransferJob& operator=(TransferJob&&) noexcept = default;
    const Snapshot& source() const { return source_; }
    Candidate& destination() { return destination_; }
    const std::optional<Snapshot>& base() const { return base_; }
    TransferMode mode() const { return mode_; }
    const RangeSet& ranges() const { return ranges_; }

private:
    Snapshot source_;
    Candidate destination_;
    TransferMode mode_;
    RangeSet ranges_;
    std::optional<Snapshot> base_;
};
}
