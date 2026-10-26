#pragma once

#include "Storage.hpp"
#include "Completion.hpp"

namespace Transfer {
namespace Detail {
struct SnapshotState;
}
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
    // Resource identity/native metadata only; payload access still requires produced.
    // The returned reference is pinned by this Snapshot.
    const StorageAPI& storage() const;
    ReadLease read() const; // nonblocking: pending/failed producer is an error
private:
    explicit Snapshot(std::shared_ptr<const Detail::SnapshotState> state);
    std::shared_ptr<const Detail::SnapshotState> state_;
    friend class Source;
    friend class Candidate;
};

class Candidate {
public:
    Candidate(const Snapshot& target, WriteLease destination);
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
