#pragma once

#include "Snapshot.hpp"
#include <mutex>
#include <optional>

namespace Transfer {
// First-stage replica: same-domain alias and atomic publication of ready snapshots.
// A transport will construct a private candidate before entering this boundary.
class Replica {
public:
    enum class Result { Published, Unchanged, Outdated, NotReady };
    Replica(DatasetId dataset, DomainId domain);
    Result publish(const Snapshot& candidate);
    std::optional<ReadLease> tryRead() const;
    void clear();

private:
    DatasetId dataset_;
    DomainId domain_;
    mutable std::mutex mutex_;
    std::optional<Snapshot> visible_;
};
}
