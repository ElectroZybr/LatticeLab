#pragma once

#include "Operation.hpp"
#include <limits>
#include <string>

namespace Transfer {
struct TransferIntent {
    const Snapshot& source;
    const StorageProviderAPI& destination;
    const StorageRequirementsAPI* requirements{}; // borrowed for inspect only
    const Projection* projection{};               // the parts the destination holds, if not all
};

struct TransportSupport {
    bool full{}, delta{}, alias{};
    std::uint64_t offsetAlignment{1}, sizeGranularity{1};
    std::uint64_t maxBytes{std::numeric_limits<std::uint64_t>::max()};
    std::size_t maxRanges{std::numeric_limits<std::size_t>::max()};
    enum class Dependency { HostReady, Native };
    Dependency dependency{Dependency::HostReady};
    std::string rejection;
};

class TransportAPI {
public:
    virtual ~TransportAPI() = default;
    // Called in the backend owner's context; native callbacks must synchronize or
    // marshal there. Requirements passed to inspect are borrowed for that call only.
    virtual TransportSupport inspect(const TransferIntent& intent) const = 0;
    // Revalidate actual allocations; inspect is preflight, not proof of native usage.
    // Before acceptance errors may throw; after acceptance report them via Operation.
    virtual Operation start(TransferJob job) = 0;
    // Advisory: Ready while new work may be accepted, Pending while capacity is held by
    // accepted work; it resolves when some of that work ends. A refusal of start while
    // admission is Pending is transient: retry after it resolves.
    virtual Completion admission() const { return {}; }
    virtual void close() = 0;             // reject new operations; never an implicit device.wait
    virtual Completion drain() const = 0; // after close: quiescence of accepted work
};
}
