#pragma once

#include <transfer/Domain.hpp>

#include "Storage.hpp"
#include "Transport.hpp"

namespace Transfer::Wgpu {
// The memory of one GPU as a domain: device buffers, uploads and copies on its queue.
// Everything runs in the device owner's context: the executor serves there (by `events`
// when there is one) and progress() is called there; the device outlives the domain.
class Domain final : public DomainAPI {
public:
    Domain(DomainId id, ::Wgpu::Device& device, ExecutorAPI& executor, ProgressAPI* events = nullptr,
           Limits limits = {})
        : device_(device), provider_(id, device), transport_(device, limits), executor_(executor), events_(events) {}

    StorageProviderAPI& provider() override { return provider_; }
    TransportAPI& transport() override { return transport_; }
    ExecutorAPI& executor() override { return executor_; }

    ::Wgpu::Device& device() const noexcept { return device_; }
    void progress() override {
        if (events_) events_->progress();
        transport_.progress();
        if (events_) events_->progress();
    }
    // After every Link into the domain drained.
    void close() { transport_.close(); }
    Completion drain() const { return transport_.drain(); }

private:
    ::Wgpu::Device& device_;
    Provider provider_;
    Transport transport_;
    ExecutorAPI& executor_;
    ProgressAPI* events_;
};
}
