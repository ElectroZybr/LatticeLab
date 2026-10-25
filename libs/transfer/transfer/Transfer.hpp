#pragma once

#include <compare>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace Transfer {

// Identities are assigned by the owner, including across reconnects. Zero is invalid.
struct DatasetId {
    std::uint64_t high{}, low{};
    auto operator<=>(const DatasetId&) const = default;
};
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

namespace Detail { struct CompletionState; struct Observer; }

// Cancellation prevents callbacks that have not yet been claimed. It does not join
// an executing callback; receivers must have an independent lifetime (e.g. weak_ptr).
class Subscription {
public:
    Subscription() = default;
    Subscription(Subscription&&) noexcept = default;
    Subscription& operator=(Subscription&&) noexcept;
    ~Subscription();
    void reset();
private:
    explicit Subscription(std::shared_ptr<Detail::Observer> observer);
    std::shared_ptr<Detail::Observer> observer_;
    friend class Completion;
};

class Completion {
public:
    enum class Status { Pending, Ready, Failed };
    Completion(); // already ready
    Status status() const;
    void requireReady() const;
    Subscription subscribe(std::function<void()> callback) const;
    std::exception_ptr observerError() const;
private:
    explicit Completion(std::shared_ptr<Detail::CompletionState> state);
    void retain(std::shared_ptr<const void> pin) const;
    std::shared_ptr<Detail::CompletionState> state_;
    friend class CompletionSource;
    friend class ReadLease;
    friend class Source;
};

// A producer must outlive its work. Destruction of an unresolved source fails it
// and releases pins; asynchronous backends own the source until work really ends.
class CompletionSource {
public:
    CompletionSource();
    CompletionSource(const CompletionSource&) = delete;
    CompletionSource& operator=(const CompletionSource&) = delete;
    ~CompletionSource();
    Completion completion() const;
    bool succeed();
    bool fail(std::exception_ptr error);
private:
    bool finish(std::exception_ptr error);
    std::shared_ptr<Detail::CompletionState> state_;
    std::exception_ptr abandoned_;
};

// Storage identity/layout are immutable. A backend may expose mutable mapping only
// through WriteLease. Raw mappings must not survive publication.
class StorageAPI {
public:
    StorageAPI(DomainId domain, Layout layout);
    virtual ~StorageAPI() = default;
    DomainId domain() const { return domain_; }
    Layout layout() const { return layout_; }
private:
    DomainId domain_;
    Layout layout_;
};
class WriteLease {
public:
    explicit WriteLease(std::unique_ptr<StorageAPI> storage);
    WriteLease(WriteLease&&) noexcept = default;
    WriteLease& operator=(WriteLease&&) noexcept = default;
    StorageAPI& storage() const;
private:
    std::unique_ptr<StorageAPI> storage_;
    friend class Source;
};
namespace Detail { struct SnapshotState; }
class ReadLease {
public:
    ReadLease(ReadLease&&) noexcept = default;
    ReadLease& operator=(ReadLease&&) noexcept = default;
    const StorageAPI& storage() const;
    Stamp stamp() const;
    void releaseAfter(const Completion& consumed);
private:
    explicit ReadLease(std::shared_ptr<const Detail::SnapshotState> state);
    std::shared_ptr<const Detail::SnapshotState> state_;
    friend class Snapshot;
};
class Snapshot {
public:
    Stamp stamp() const;
    Layout layout() const;
    DomainId domain() const;
    Completion produced() const;
    ReadLease read() const; // nonblocking: pending/failed producer is an error
private:
    explicit Snapshot(std::shared_ptr<const Detail::SnapshotState> state);
    std::shared_ptr<const Detail::SnapshotState> state_;
    friend class Source;
};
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

// First-stage replica: same-domain alias and atomic publication of ready snapshots.
// A transport will construct a private candidate before entering this boundary.
class Replica {
public:
    enum class Result { Published, Unchanged, Outdated, NotReady };
    Replica(DatasetId dataset, DomainId domain);
    Result publish(const Snapshot& candidate);
    std::optional<ReadLease> tryRead() const;
private:
    DatasetId dataset_;
    DomainId domain_;
    mutable std::mutex mutex_;
    std::optional<Snapshot> visible_;
};
}
