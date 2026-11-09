#pragma once

#include <chrono>
#include <cstdint>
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

/// Takes the versions another node publishes on a channel of the data connection and says of each
/// that it arrived whole: the far end of a one-way measure of the network edge. Runs in Network::serve.
class PullSink {
public:
    /// The message on the data connection saying that a version arrived.
    static constexpr Fabric::Tag Tag = 2;

    PullSink(std::string key, std::shared_ptr<Fabric::Peer> peer, std::uint32_t channel)
        : key_(std::move(key)), channel_(channel), peer_(std::move(peer)), receiver_(Dataset, Remote, *peer_, channel),
          link_(receiver_.source(), memory_, receiver_.transport(), executor_) {
        arrived_ =
            link_.followLatest([this](Transfer::ReadLease) { said_.push_back(peer_->send(Tag, std::span{&Word, 1})); });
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
        std::erase_if(said_, [](const auto& sent) { return sent.status() != Async::Completion::Status::Pending; });
        if (stopped_ && !closed_ && link_.drain().status() != Async::Completion::Status::Pending) {
            receiver_.close();
            closed_ = true;
        }
    }

    void stop() {
        if (!stopped_) link_.close();
        stopped_ = true;
    }

    bool finished() {
        return closed_ && said_.empty() && receiver_.transport().drain().status() != Async::Completion::Status::Pending;
    }

private:
    class Inline final : public Transfer::ExecutorAPI {
    public:
        bool post(std::function<void()> work) override {
            work();
            return true;
        }
    };

    static constexpr Transfer::DatasetId Dataset{9, 2};
    static constexpr Transfer::DomainId Remote{0xFFFF'FF01}, Local{0xFFFF'FF02};
    static inline const std::byte Word{1};

    std::string key_;
    std::uint32_t channel_;
    std::shared_ptr<Fabric::Peer> peer_;
    Transfer::Cpu::Provider memory_{Local};
    Inline executor_;
    Transfer::Fabric::Receiver receiver_;
    Transfer::Link link_;
    Transfer::Subscription arrived_;
    std::vector<Async::Result<void>> said_;
    bool stopped_ = false;
    bool closed_ = false;
};

}
