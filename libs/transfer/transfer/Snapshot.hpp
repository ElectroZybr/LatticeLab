#pragma once

#include "Storage.hpp"
#include "Types.hpp"
#include "Projection.hpp"

namespace Transfer {
namespace Detail {
struct SnapshotState;
}
class Snapshot;
class ReadLease {
public:
    ReadLease(ReadLease&&) noexcept = default;
    ReadLease& operator=(ReadLease&&) noexcept = default;
    const StorageAPI& storage() const;
    Stamp stamp() const;
    Snapshot snapshot() const; // same immutable version, including the lease's shared owner
    void releaseAfter(const Completion& consumed);

private:
    explicit ReadLease(std::shared_ptr<const Detail::SnapshotState> state);
    std::shared_ptr<const Detail::SnapshotState> state_;
    friend class Snapshot;
    friend class Input;
};

class Snapshot {
public:
    Stamp stamp() const;
    Layout layout() const;
    DomainId domain() const;
    Completion produced() const;
    // Resource identity/native metadata only; payload access still requires produced.
    // The returned reference is pinned by this Snapshot.
    const StorageAPI& storage() const;
    ReadLease read() const; // nonblocking: pending/failed producer is an error
private:
    explicit Snapshot(std::shared_ptr<const Detail::SnapshotState> state);
    std::shared_ptr<StorageAPI> takeStorageIfUnique();
    std::shared_ptr<const Detail::SnapshotState> state_;
    friend class Source;
    friend class Candidate;
    friend class ReadLease;
    friend class Versions;
};

class Candidate {
public:
    Candidate(const Snapshot& target, WriteLease destination);
    /// A version of `projection` of the target: the layout of the projection.
    Candidate(const Snapshot& target, const Projection& projection, WriteLease destination);
    Candidate(Candidate&&) noexcept = default;
    Candidate& operator=(Candidate&&) noexcept = default;
    Stamp stamp() const { return stamp_; }
    StorageAPI& storage() const;
    Snapshot seal(Completion produced = {}) &&;

private:
    Stamp stamp_;
    WriteLease destination_;
};
}
