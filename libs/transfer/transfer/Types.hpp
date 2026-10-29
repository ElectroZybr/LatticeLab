#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include <async/Completion.hpp>

namespace Transfer {
using Async::Completion;
using Async::CompletionSource;
using Async::Subscription;

// Identities are assigned by the owner, including across reconnects. Zero is invalid.
struct DatasetId {
    std::uint64_t high{}, low{};
    auto operator<=>(const DatasetId&) const = default;
};

// A new identity, unique to this run of the process: the high part is random per process,
// the low part counts. For owners that have no identity of their own to derive one from.
DatasetId uniqueDataset();

struct DomainId {
    std::uint64_t value{};
    auto operator<=>(const DomainId&) const = default;
};

struct Version {
    std::uint64_t epoch{}, revision{};
    auto operator<=>(const Version&) const = default;
};

struct Stamp {
    DatasetId dataset;
    Version version;
    bool operator==(const Stamp&) const = default;
};

struct Layout {
    std::uint64_t bytes{};
    std::uint64_t alignment{1};
    std::uint64_t schema{};
    auto operator<=>(const Layout&) const = default;
    void validate() const;
};

struct ByteRange {
    std::uint64_t offset{}, size{};
    auto operator<=>(const ByteRange&) const = default;
};

class RangeSet {
public:
    RangeSet(std::uint64_t extent, std::span<const ByteRange> ranges);
    std::span<const ByteRange> ranges() const { return ranges_; }
    std::uint64_t bytes() const;

private:
    std::vector<ByteRange> ranges_;
};
}
