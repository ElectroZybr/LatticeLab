#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

#include "PullSink.hpp"

namespace Nodes {

/// The owner's half of a Route between nodes: a generated dataset goes from `device` to host memory
/// and is published on a channel of the data connection for a PullSink on the other node.
/// Runs in the owner's context of the device, after Endpoint::serve.
class Carry {
public:
    using Clock = std::chrono::steady_clock;

    /// `device` — where the data lives, null — host memory; it and `peer` outlive this.
    Carry(std::shared_ptr<Fabric::Peer> peer, std::uint32_t channel, std::uint64_t bytes, Transfer::DomainAPI* device)
        : device_(device), peer_(std::move(peer)),
          source_(Dataset, memory_, Transfer::Layout{bytes, 64, 1}, {.buffers = 4}) {
        if (device_) {
            upload_.emplace(source_, device_->provider(), device_->transport(), executor_);
            down_.emplace(upload_->replica(), std::vector<Transfer::RouteHop>{{staging_, device_->transport()}},
                          executor_);
            onDevice_ = upload_->followLatest([this](Transfer::ReadLease) { started_ = Clock::now(); });
            publisher_.emplace(down_->hop(0).replica(), *peer_, channel, 1);
        } else
            publisher_.emplace(source_, *peer_, channel, 1);
    }

    ~Carry() {
        publisher_->close();
        if (down_) down_->close();
        if (upload_) upload_->close();
        const auto pending = [](const auto& stage) {
            return stage && stage->drain().status() == Async::Completion::Status::Pending;
        };
        const auto deadline = Clock::now() + std::chrono::seconds{1};
        while ((pending(down_) || pending(upload_)) && Clock::now() < deadline) device_->serve();
    }

    /// The next version, its bytes from `fill(byte index)`; the clock starts when it is at its device.
    template<typename Fill>
    void send(Fill&& fill) {
        arrived_ = peer_->receive(PullSink::Tag);
        auto write = source_.write();
        if (!write) throw std::runtime_error("carry: the source is busy");
        auto bytes = Transfer::Cpu::map(write->lease());
        for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = fill(i);
        started_ = Clock::now();
        latest_ = write->publish(Transfer::Changes::full());
    }

    void serve() {
        publisher_->serve();
        if (device_) device_->serve();
    }

    bool arrived() const { return arrived_ && arrived_->status() != Async::Completion::Status::Pending; }

    /// Seconds from the device to the far end, once it arrived; throws what failed on the way.
    double finish() {
        arrived_->get();
        return std::chrono::duration<double>(Clock::now() - started_).count();
    }

private:
    static constexpr Transfer::DatasetId Dataset{9, 3};

    Transfer::DomainAPI* device_;
    std::shared_ptr<Fabric::Peer> peer_;
    Transfer::Cpu::Provider memory_{Transfer::DomainId{0xFFFF'FF04}}, staging_{Transfer::DomainId{0xFFFF'FF05}};
    InlineExecutor executor_;
    Transfer::Source source_;
    std::optional<Transfer::Link> upload_;
    std::optional<Transfer::Route> down_;
    std::optional<Transfer::Fabric::Publisher> publisher_;
    Transfer::Subscription onDevice_;
    std::optional<Transfer::Snapshot> latest_;
    std::optional<Async::Result<std::vector<std::byte>>> arrived_;
    Clock::time_point started_{};
};

}
