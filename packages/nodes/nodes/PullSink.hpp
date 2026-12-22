#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <fabric/Endpoint.hpp>
#include <transfer/Transfer.hpp>
#include <transfer-cpu/Storage.hpp>
#include <transfer/adapters/Fabric.hpp>

namespace Nodes {

class InlineExecutor final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> work) override {
        work();
        return true;
    }
};

/// A transport that tells when its last copy began: a Link starts it inside the publication of the
/// hop before, and what follows that publication sees only the copy already under way.
class TimedTransport final : public Transfer::TransportAPI {
public:
    using Clock = std::chrono::steady_clock;

    explicit TimedTransport(Transfer::TransportAPI& inner) : inner_(inner) {}

    Transfer::TransportSupport inspect(const Transfer::TransferIntent& intent) const override {
        return inner_.inspect(intent);
    }
    Transfer::Operation start(Transfer::TransferJob job) override {
        started_ = Clock::now();
        return inner_.start(std::move(job));
    }
    Transfer::Completion admission() const override { return inner_.admission(); }
    void close() override { inner_.close(); }
    Transfer::Completion drain() const override { return inner_.drain(); }

    Clock::time_point started() const noexcept { return started_; }

private:
    Transfer::TransportAPI& inner_;
    Clock::time_point started_{};
};

/// The consumer's half of a Route between nodes: takes the versions another node publishes on a
/// channel of the data connection, carries them on to `device` when there is one, and says of each
/// that it arrived whole at the end. Runs in Network::serve, in the owner's context of the device.
class PullSink {
public:
    /// The message on the data connection saying that a version arrived: the seconds (f64) of the last
    /// hop, from host memory to the device; 0 without one.
    static constexpr Fabric::Tag Tag = 2;

    /// `device` — the last domain of the way, null — host memory; it outlives the sink.
    PullSink(std::string key, std::shared_ptr<Fabric::Peer> peer, std::uint32_t channel,
             Transfer::DomainAPI* device = nullptr)
        : key_(std::move(key)), channel_(channel), device_(device), peer_(std::move(peer)),
          receiver_(Dataset, Remote, *peer_, channel),
          timed_(device ? std::optional<TimedTransport>{std::in_place, device->transport()} : std::nullopt),
          route_(receiver_.source(), hops(), executor_) {
        arrived_ = route_.followLatest([this](Transfer::ReadLease) { say(); });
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
        said_.remove_if([](const Said& said) { return said.sent->status() != Async::Completion::Status::Pending; });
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
    using Clock = TimedTransport::Clock;

    /// A buffer stays where it is until its send ends.
    struct Said {
        double seconds = 0;
        std::optional<Async::Result<void>> sent;
    };

    void say() {
        auto& said = said_.emplace_back();
        if (timed_) said.seconds = std::chrono::duration<double>(Clock::now() - timed_->started()).count();
        said.sent = peer_->send(Tag, std::as_bytes(std::span{&said.seconds, 1}));
    }

    std::vector<Transfer::RouteHop> hops() {
        std::vector<Transfer::RouteHop> way{{memory_, receiver_.transport()}};
        if (timed_) way.push_back({device_->provider(), *timed_});
        return way;
    }

    static constexpr Transfer::DatasetId Dataset{9, 2};
    static constexpr Transfer::DomainId Remote{0xFFFF'FF01}, Local{0xFFFF'FF02};

    std::string key_;
    std::uint32_t channel_;
    Transfer::DomainAPI* device_;
    std::shared_ptr<Fabric::Peer> peer_;
    Transfer::Cpu::Provider memory_{Local};
    InlineExecutor executor_;
    Transfer::Fabric::Receiver receiver_;
    std::optional<TimedTransport> timed_;
    Transfer::Route route_;
    std::list<Said> said_;
    Transfer::Subscription arrived_;
    bool stopped_ = false;
    bool closed_ = false;
};

}
