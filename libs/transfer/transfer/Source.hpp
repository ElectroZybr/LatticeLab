#pragma once

#include "Snapshot.hpp"
#include <deque>
#include <mutex>
#include <optional>

namespace Transfer {
struct Changes {
    std::optional<Stamp> base;
    std::vector<ByteRange> ranges;
    static Changes full() { return {}; }
    static Changes since(Stamp base, std::vector<ByteRange> ranges);
};
struct ChangePlan {
    bool full;
    RangeSet ranges;
};

// Publication is serialized by the owning service; readers use immutable snapshots.
// The bounded journal contains metadata only, never old allocations.
class Source {
public:
    explicit Source(DatasetId dataset, std::size_t journalLimit = 64);
    Snapshot publish(WriteLease write, Changes changes = Changes::full(),
                     Completion produced = {});
    std::optional<Snapshot> latest() const;
    ChangePlan changesSince(Stamp base, const Snapshot& target) const;
private:
    struct Entry { Stamp target; std::optional<Stamp> base; RangeSet ranges; };
    DatasetId dataset_;
    std::size_t journalLimit_;
    mutable std::mutex mutex_;
    std::optional<Snapshot> latest_;
    std::deque<Entry> journal_;
};
}
