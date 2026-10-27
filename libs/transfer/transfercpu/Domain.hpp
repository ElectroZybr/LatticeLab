#pragma once

#include <transfer/Domain.hpp>

#include "Storage.hpp"
#include "Transport.hpp"

namespace Transfer::Cpu {
// Host memory of this process as a domain: host allocations, synchronous copies, and
// deliveries in the given serial context, served by `events` when there is one.
class Domain final : public DomainAPI {
public:
    Domain(DomainId id, ExecutorAPI& executor, ProgressAPI* events = nullptr)
        : provider_(id), executor_(executor), events_(events) {}

    StorageProviderAPI& provider() override { return provider_; }
    TransportAPI& transport() override { return transport_; }
    ExecutorAPI& executor() override { return executor_; }
    void progress() override {
        if (events_) events_->progress();
    }

    // After every Link into the domain drained.
    void close() { transport_.close(); }
    Completion drain() const { return transport_.drain(); }

private:
    Provider provider_;
    Transport transport_;
    ExecutorAPI& executor_;
    ProgressAPI* events_;
};
}
