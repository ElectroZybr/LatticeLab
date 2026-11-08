#pragma once

#include <transfer/Transport.hpp>
#include <transfer/Executor.hpp>
#include <wgpu/Device.hpp>

namespace Transfer::Wgpu {
struct Limits {
    std::size_t inFlight{2};
    std::uint64_t stagingBytes{64ull << 20};
    // An upload goes in pieces of this size, each submitted at once: the bus works while the host
    // copies the next. Whole 4-byte words; 0 — in one piece.
    std::uint64_t chunkBytes{4ull << 20};
};

struct Stats {
    std::size_t inFlight{}, stagingBuffers{};
    std::uint64_t stagingBytes{}, stagingAllocations{}, stagingReuses{};
};

namespace Detail {
struct TransportState;
}

// Single device-owner context: all calls, serve() included, are serialized there;
// concurrent calls from two threads are rejected. Calls serve() to service callbacks.
// Device and backend code must outlive drain and all external GPU leases.
class Transport final : public TransportAPI, public ServeAPI {
public:
    explicit Transport(::Wgpu::Device& device, Limits limits = {});
    ~Transport();
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;
    TransportSupport inspect(const TransferIntent& intent) const override;
    Operation start(TransferJob job) override;
    Completion admission() const override; // Pending while in-flight or staging limits are held
    void serve() override;
    void close() override;
    Completion drain() const override;
    Stats stats() const;

private:
    std::shared_ptr<Detail::TransportState> state_;
};
}
