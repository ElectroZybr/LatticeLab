#pragma once

#include <transfer/Transport.hpp>

namespace Transfer::Cpu {
// Synchronous host copies; Link waits asynchronously for producers before start.
class Transport final : public TransportAPI {
public:
    TransportSupport inspect(const TransferIntent& intent) const override;
    Operation start(TransferJob job) override;
    void close() override;
    Completion drain() const override;

private:
    bool closed_{};
};
}
