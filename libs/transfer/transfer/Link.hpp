#pragma once

#include "Replica.hpp"
#include "Transport.hpp"
#include "Executor.hpp"

namespace Transfer {
struct LinkOptions {
    PoolLimits destination{}; // buffers of the Replica a Link creates for itself
    bool preferAlias{true};
    std::size_t requests{8}; // exact requests queued or in flight; more fail as backpressure
    bool latest{true};       // follow the latest version; false — only exact requests move data
    // Only these parts of every version, packed: the Replica holds versions of the projection.
    Projector projection{};
};

namespace Detail {
struct LinkState;
struct RequestState;
}

// One exact version in the Link's domain. The result is its own: a newer latest does not
// replace it. Cancel stops delivery and releases the source pin; started work may still
// finish and update latest. The Request holds its result until it is destroyed.
class Request {
public:
    enum class Status { Pending, Ready, Failed, Cancelled };
    Stamp target() const;
    Status status() const;
    Completion completion() const; // Ready, or Failed for failure and cancellation
    ReadLease read() const;        // Ready only; otherwise the failure or a not-ready error
    void cancel();

private:
    explicit Request(std::shared_ptr<Detail::RequestState> state);
    std::shared_ptr<Detail::RequestState> state_;
    friend class Link;
};

// Moves versions of a source into a Replica: one in-flight transfer, coalesced followLatest,
// exact requests. Exact requests and latest alternate while both have work: neither starves.
// The source may be another Link's Replica: Links chain. Source/replica/provider/transport/
// serial executor must outlive close()+drain(). A Replica the Link created is closed with
// it, which closes the Links that follow it; a given Replica stays with its owner. A shared
// transport is not closed by Link: its owner closes it after all its Links drain.
class Link {
public:
    Link(SourceAPI& source, StorageProviderAPI& destination, TransportAPI& transport, ExecutorAPI& executor,
         LinkOptions options = {});
    Link(SourceAPI& source, Replica& destination, TransportAPI& transport, ExecutorAPI& executor,
         LinkOptions options = {});
    ~Link();
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;
    Subscription followLatest(std::function<void(ReadLease)> callback);
    Request request(Snapshot target);
    std::optional<ReadLease> read() const;
    Replica& replica() const;
    TransferStats stats() const;
    PoolStats poolStats() const;
    std::exception_ptr error() const;
    void close();
    Completion drain() const;

private:
    void start();
    std::shared_ptr<Detail::LinkState> state_;
};
}
