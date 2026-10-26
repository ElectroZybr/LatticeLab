#pragma once

#include "Source.hpp"
#include "Transport.hpp"
#include "Executor.hpp"

namespace Transfer {
struct LinkOptions {
    PoolLimits destination{};
    bool preferAlias{true};
};

namespace Detail {
struct LinkState;
}

// One in-flight transfer, coalesced followLatest, and a bounded destination pool.
// Source/provider/transport/serial executor must outlive close()+drain(). A shared
// transport is not closed by Link: its owner closes it after all its Links drain.
class Link {
public:
    Link(Source& source, StorageProviderAPI& destination, TransportAPI& transport, ExecutorAPI& executor,
         LinkOptions options = {});
    ~Link();
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;
    Subscription followLatest(std::function<void(ReadLease)> callback);
    std::optional<ReadLease> tryRead() const;
    TransferStats stats() const;
    PoolStats poolStats() const;
    std::exception_ptr error() const;
    void close();
    Completion drain() const;

private:
    std::shared_ptr<Detail::LinkState> state_;
};
}
