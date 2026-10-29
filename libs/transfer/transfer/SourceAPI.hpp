#pragma once

#include "Snapshot.hpp"
#include <deque>
#include <functional>
#include <optional>
#include <vector>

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

// The read side of a Dataset that a Link follows: Source, where it is written, and
// Replica, where a Link placed it. A Replica is the source of the next Link in a chain.
class SourceAPI {
public:
    virtual ~SourceAPI() = default;
    virtual DatasetId dataset() const = 0;
    virtual std::optional<Snapshot> latest() const = 0;
    // Metadata only: the ranges changed from base to target, or full when unknown.
    virtual ChangePlan changesSince(Stamp base, const Snapshot& target) const = 0;
    virtual Subscription subscribe(std::function<void()> changed) = 0;
    virtual bool isClosed() const = 0;
    // 1: the latest allocation is rewritten in place, so a follower releases its alias of it.
    virtual std::size_t bufferCapacity() const = 0;
};

namespace Detail {
// Bounded history of published changes; the owner serializes access.
class Journal {
public:
    explicit Journal(std::size_t limit) : limit_(limit) {}
    void record(Stamp target, std::optional<Stamp> base, RangeSet ranges);
    ChangePlan since(DatasetId dataset, Stamp base, const Snapshot& target) const;

private:
    struct Entry {
        Stamp target;
        std::optional<Stamp> base;
        RangeSet ranges;
    };
    std::deque<Entry> entries_;
    std::size_t limit_;
};
}
}
