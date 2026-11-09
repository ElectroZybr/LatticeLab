#pragma once

#include "Link.hpp"

#include <memory>
#include <vector>

namespace Transfer {
// One step of a Route: the domain it delivers into and the transport that gets there.
struct RouteHop {
    StorageProviderAPI& destination;
    TransportAPI& transport;
    LinkOptions options{};
};

// A Dataset carried through intermediate domains: a chain of Links owned as one. Each hop
// follows the Replica of the one before it and starts once a version is whole there; delta
// comes from its journal. Source/providers/transports/executor must outlive close()+drain().
class Route {
public:
    Route(SourceAPI& source, std::vector<RouteHop> hops, ExecutorAPI& executor);
    ~Route();
    Route(const Route&) = delete;
    Route& operator=(const Route&) = delete;

    // The version at the end of the chain.
    std::optional<ReadLease> read() const;
    Subscription followLatest(std::function<void(ReadLease)> callback);
    // The failure of the hop nearest to the source; a later version may still go through.
    std::exception_ptr error() const;
    std::size_t hops() const noexcept { return links_.size(); }
    const Link& hop(std::size_t index) const;

    void close();
    Completion drain() const; // every hop is over

private:
    struct Drain;
    std::vector<std::unique_ptr<Link>> links_;
    std::shared_ptr<Drain> drained_;
};
}
