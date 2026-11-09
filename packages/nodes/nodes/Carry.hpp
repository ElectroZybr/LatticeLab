#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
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
    using Clock = TimedTransport::Clock;

    /// `device` — where the data lives, null — host memory; it and `peer` outlive this.
    Carry(std::shared_ptr<Fabric::Peer> peer, std::uint32_t channel, std::uint64_t bytes, Transfer::DomainAPI* device)
        : device_(device), peer_(std::move(peer)),
          source_(Dataset, memory_, Transfer::Layout{bytes, 64, 1}, {.buffers = 4}) {
        if (device_) {
            upload_.emplace(source_, device_->provider(), device_->transport(), executor_);
            timed_.emplace(device_->transport());
            down_.emplace(upload_->replica(), std::vector<Transfer::RouteHop>{{staging_, *timed_}}, executor_);
            atHost_ = down_->followLatest([this](Transfer::ReadLease) { hostAt_ = Clock::now(); });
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

    /// The next version, its bytes from `fill(byte index)`.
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

    /// Seconds of a version on each leg of its way.
    struct Legs {
        double down = 0;    // the device to host memory here
        double network = 0; // what is left: the network, and the word back that it arrived
        double up = 0;      // host memory to the device there
        double total = 0;
    };

    /// Once it arrived; throws what failed on the way.
    Legs finish() {
        const auto word = arrived_->get();
        // With a device the clock starts when the data, already on it, begins to leave.
        const auto from = timed_ ? timed_->started() : started_;
        Legs legs{.total = std::chrono::duration<double>(Clock::now() - from).count()};
        if (word.size() == sizeof(double)) std::memcpy(&legs.up, word.data(), sizeof(double));
        if (device_) legs.down = std::max(std::chrono::duration<double>(hostAt_ - from).count(), 0.0);
        legs.network = std::max(legs.total - legs.down - legs.up, 0.0);
        return legs;
    }

private:
    static constexpr Transfer::DatasetId Dataset{9, 3};

    Transfer::DomainAPI* device_;
    std::shared_ptr<Fabric::Peer> peer_;
    Transfer::Cpu::Provider memory_{Transfer::DomainId{0xFFFF'FF04}}, staging_{Transfer::DomainId{0xFFFF'FF05}};
    InlineExecutor executor_;
    Transfer::Source source_;
    std::optional<TimedTransport> timed_;
    std::optional<Transfer::Link> upload_;
    std::optional<Transfer::Route> down_;
    std::optional<Transfer::Fabric::Publisher> publisher_;
    Transfer::Subscription atHost_;
    std::optional<Transfer::Snapshot> latest_;
    std::optional<Async::Result<std::vector<std::byte>>> arrived_;
    Clock::time_point started_{}, hostAt_{};
};

}
