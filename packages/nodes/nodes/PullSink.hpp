#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <fabric/Endpoint.hpp>
#include <transfer/Transfer.hpp>
#include <transfercpu/Storage.hpp>
#include <transferfabric/Fabric.hpp>

namespace Nodes {

class InlineExecutor final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> work) override {
        work();
        return true;
    }
};

/// The consumer's half of a Route between nodes: takes the versions another node publishes on a
/// channel of the data connection, carries them on to `device` when there is one, and says of each
/// that it arrived whole at the end. Runs in Network::serve, in the owner's context of the device.
class PullSink {
public:
    /// The message on the data connection saying that a version arrived.
    static constexpr Fabric::Tag Tag = 2;

    /// `device` — the last domain of the way, null — host memory; it outlives the sink.
    PullSink(std::string key, std::shared_ptr<Fabric::Peer> peer, std::uint32_t channel,
             Transfer::DomainAPI* device = nullptr)
        : key_(std::move(key)), channel_(channel), device_(device), peer_(std::move(peer)),
          receiver_(Dataset, Remote, *peer_, channel),
          route_(receiver_.source(), hops(memory_, receiver_.transport(), device), executor_) {
        arrived_ = route_.followLatest(
            [this](Transfer::ReadLease) { said_.push_back(peer_->send(Tag, std::span{&Word, 1})); });
    }

    ~PullSink() {
        stop();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{1};
        while (!finished() && std::chrono::steady_clock::now() < deadline) serve();
    }

    const std::string& key() const noexcept { return key_; }
    std::uint32_t channel() const noexcept { return channel_; }

    /// After Endpoint::serve.
    void serve() {
        if (peer_->status() == Fabric::Peer::Status::Closed) stop();
        if (!closed_) receiver_.serve();
        if (device_) device_->serve();
        std::erase_if(said_, [](const auto& sent) { return sent.status() != Async::Completion::Status::Pending; });
        if (stopped_ && !closed_ && route_.drain().status() != Async::Completion::Status::Pending) {
            receiver_.close();
            closed_ = true;
        }
    }

    void stop() {
        if (!stopped_) route_.close();
        stopped_ = true;
    }

    /// The version at the end of the way.
    std::optional<Transfer::ReadLease> read() const { return route_.read(); }

    bool finished() {
        return closed_ && said_.empty() && receiver_.transport().drain().status() != Async::Completion::Status::Pending;
    }

private:
    static std::vector<Transfer::RouteHop> hops(Transfer::StorageProviderAPI& memory, Transfer::TransportAPI& network,
                                                Transfer::DomainAPI* device) {
        std::vector<Transfer::RouteHop> way{{memory, network}};
        if (device) way.push_back({device->provider(), device->transport()});
        return way;
    }

    static constexpr Transfer::DatasetId Dataset{9, 2};
    static constexpr Transfer::DomainId Remote{0xFFFF'FF01}, Local{0xFFFF'FF02};
    static inline const std::byte Word{1};

    std::string key_;
    std::uint32_t channel_;
    Transfer::DomainAPI* device_;
    std::shared_ptr<Fabric::Peer> peer_;
    Transfer::Cpu::Provider memory_{Local};
    InlineExecutor executor_;
    Transfer::Fabric::Receiver receiver_;
    Transfer::Route route_;
    Transfer::Subscription arrived_;
    std::vector<Async::Result<void>> said_;
    bool stopped_ = false;
    bool closed_ = false;
};

}
