#pragma once

#include <memory>

#include "Domain.hpp"
#include "Link.hpp"

namespace Transfer {
// The latest version of a Dataset in a consumer's domain, wherever its Source lives: a
// Link following the Source into that domain. A new layout of the Source is followed too.
// latest() is shared with reads or GPU work in flight and stays valid while they hold it.
// Methods and destruction run in the domain's executor context; close(), then serving
// the domain until idle(), precede destruction. Source and domain outlive idle().
class Input final {
public:
    Input(SourceAPI& source, DomainAPI& domain, LinkOptions options = {});
    ~Input();
    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;

    // Null until the first version arrives.
    std::shared_ptr<const ReadLease> latest() const;
    // Movable access to the same immutable version. Retains the shared Input reader,
    // including through releaseAfter(), so idle() still waits for its consumption.
    std::optional<ReadLease> tryRead() const;
    TransferStats stats() const;
    std::exception_ptr error() const;
    void close();
    // Closed, the Link drained and every lease given out released. Serves the domain
    // (DomainAPI::progress) while it waits, never blocks.
    bool idle() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
}
