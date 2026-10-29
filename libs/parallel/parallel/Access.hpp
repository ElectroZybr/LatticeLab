#pragma once

#include <optional>
#include <span>
#include <transfer/Snapshot.hpp>
#include "Region.hpp"

namespace Parallel {

enum class AccessMode { Read, Write, ReadWrite };

/// Dependency declaration, not a pointer, lease, replica or placement decision.
/// Reduce needs an operator/identity/order contract and is deliberately not a bare flag.
class Access {
    using Error = Lattice::Exception<Access>;

public:
    static Access read(const Transfer::Snapshot& snapshot, Region region) {
        return {snapshot.stamp().dataset, snapshot.layout().schema, region, AccessMode::Read, snapshot.stamp()};
    }
    static Access write(Transfer::DatasetId resource, uint64_t schema, Region region) {
        return {resource, schema, region, AccessMode::Write, {}};
    }
    static Access readWrite(const Transfer::Snapshot& snapshot, Region region) {
        return {snapshot.stamp().dataset, snapshot.layout().schema, region, AccessMode::ReadWrite, snapshot.stamp()};
    }
    Transfer::DatasetId resource() const noexcept { return resource_; }
    uint64_t schema() const noexcept { return schema_; }
    Region region() const noexcept { return region_; }
    AccessMode mode() const noexcept { return mode_; }
    std::optional<Transfer::Stamp> input() const noexcept { return input_; }
    void validate(const Transfer::ReadLease& lease) const {
        if (!input_ || lease.stamp() != *input_ || lease.storage().layout().schema != schema_)
            throw Error("resident snapshot does not satisfy the declared exact input");
    }
    bool conflicts(const Access& other) const noexcept {
        if (resource_ != other.resource_ || (mode_ == AccessMode::Read && other.mode_ == AccessMode::Read))
            return false;
        // Different structural schemas do not prove disjointness in the same resource.
        return schema_ != other.schema_ || region_.overlaps(other.region_);
    }

private:
    Access(Transfer::DatasetId resource, uint64_t schema, Region region, AccessMode mode,
           std::optional<Transfer::Stamp> input)
        : resource_(resource), schema_(schema), region_(region), mode_(mode), input_(input) {
        if (resource == Transfer::DatasetId{}) throw Error("access requires a resource identity");
    }
    Transfer::DatasetId resource_;
    uint64_t schema_;
    Region region_;
    AccessMode mode_;
    std::optional<Transfer::Stamp> input_;
};

/// Concurrent writers of one result must explicitly prove disjointness. This does not
/// schedule, merge results or authorize writing into an already published snapshot.
inline void validateConcurrentWrites(std::span<const Access> writes) {
    using Error = Lattice::Exception<Access>;
    for (size_t i = 0; i < writes.size(); ++i) {
        if (writes[i].mode() == AccessMode::Read) throw Error("expected a write declaration");
        for (size_t j = 0; j < i; ++j)
            if (writes[i].conflicts(writes[j])) throw Error("concurrent write regions may overlap");
    }
}

/// A pinned exact input, including a pending producer. A delivered snapshot can replace
/// its placement only when its Stamp/schema match; latest is never silently substituted.
class Dependency {
public:
    Dependency(Transfer::Snapshot snapshot, Region region)
        : access_(Access::read(snapshot, region)), snapshot_(snapshot) {}
    const Access& access() const noexcept { return access_; }
    Transfer::Completion produced() const { return snapshot_.produced(); }
    std::optional<Transfer::ReadLease> tryAcquire() const { return tryAcquire(snapshot_); }
    std::optional<Transfer::ReadLease> tryAcquire(const Transfer::Snapshot& resident) const {
        if (resident.stamp() != snapshot_.stamp() || resident.layout() != snapshot_.layout())
            throw Lattice::Exception<Dependency>("delivery does not match the exact input snapshot");
        if (resident.produced().status() == Transfer::Completion::Status::Pending) return {};
        auto lease = resident.read();
        access_.validate(lease);
        return lease;
    }

private:
    Access access_;
    Transfer::Snapshot snapshot_;
};
}
