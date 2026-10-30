#pragma once

#include <chrono>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <Lattice/kernel/Status.hpp>
#include <cli/Terminal.hpp>

#include "Network.hpp"

namespace Nodes {

/// Another node, known by its key: connections from it are accepted, and with an address it
/// is connected to as well. Either connection carries the commands.
class RemoteNode {
    Network& network_;
    Control::PeerId outgoing_ = 0;
    std::string allowed_;
    std::chrono::steady_clock::time_point seen_{};

    /// The connection commands go by: a ready one, ours first; else ours, else the one it opened here.
    std::optional<Control::PeerId> link() const {
        const auto ready = [&](std::optional<Control::PeerId> id) {
            const auto* peer = id ? network_.peer(*id) : nullptr;
            return peer && peer->state == Network::State::Ready;
        };
        const auto ours = outgoing_ ? std::optional{outgoing_} : std::nullopt;
        const auto theirs = network_.incoming(key);
        if (ready(ours)) return ours;
        if (ready(theirs)) return theirs;
        return ours ? ours : theirs;
    }

public:
    std::string address;
    std::string key;
    std::chrono::milliseconds timeout{5000};
    /// Shown on the node: the state of its best connection, the round trip of its ping.
    Lattice::Status status;

    explicit RemoteNode(Network& network) : network_(network) {}
    ~RemoteNode() {
        if (!allowed_.empty()) network_.release(allowed_);
        if (outgoing_) network_.disconnect(outgoing_);
    }
    RemoteNode(const RemoteNode&) = delete;
    RemoteNode& operator=(const RemoteNode&) = delete;

    void serve() {
        if (key.empty()) return;
        if (allowed_ != key) {
            if (!allowed_.empty()) network_.release(allowed_);
            network_.claim(key);
            allowed_ = key;
        }
        if (!outgoing_ && !address.empty()) outgoing_ = network_.connect(address, key);
        report();
    }

    /// The node's status from its link: every answer is a sign of life with the latest round trip.
    void report() {
        using State = Lattice::Status::State;
        const auto id = link();
        const auto* peer = id ? network_.peer(*id) : nullptr;
        if (!peer) {
            const auto now = status.read();
            // Without an address there is nothing to try: it is offline until it connects here.
            const auto waiting = address.empty() ? State::Offline : State::Connecting;
            if (now.state != waiting && now.state != State::Lost && now.state != State::Left) status.set(waiting);
            return;
        }
        constexpr State states[] = {State::Connecting, State::Ready, State::Failed,
                                    State::Lost,       State::Left,  State::Offline};
        const auto state = states[size_t(peer->state)];
        const auto shown = status.read();
        const auto detail = peer->state == Network::State::Refused ? "refused: " + peer->refusal : std::string{};
        if (shown.state != state || shown.detail != detail) status.set(state, detail);
        if (state == State::Ready && peer->seen != seen_) {
            seen_ = peer->seen;
            status.touch(peer->latency ? std::optional<std::chrono::nanoseconds>{*peer->latency} : std::nullopt);
        }
    }

    std::string describe() const {
        const auto id = link();
        const auto* peer = id ? network_.peer(*id) : nullptr;
        if (!peer) return key.empty() ? "no key" : address.empty() ? "waiting for it to connect" : "not connected";
        auto text =
            std::format("{} {}", Network::stateName(peer->state), peer->incoming ? "(it connected here)" : address);
        if (peer->state == Network::State::Ready)
            text += std::format(", {} (instance {:x})", peer->handshake.name, peer->handshake.instance);
        if (peer->latency) text += std::format(", round trip {} µs", peer->latency->count());
        if (!peer->refusal.empty()) text += ": " + peer->refusal;
        return text;
    }

    /// Shows `text` there, in its log; does not wait.
    void message(const std::string& text) {
        serve();
        const auto id = link();
        if (!id || !network_.message(*id, text)) throw std::runtime_error("the node is not ready");
    }

    /// Output of `line` there; waits up to the timeout, serving the network meanwhile.
    std::string exec(std::string line) {
        serve();
        const auto id = link();
        if (!id) throw std::runtime_error("the node is not connected");
        auto result = network_.exec(*id, std::move(line), timeout);
        while (result.status() == Async::Completion::Status::Pending) {
            network_.serve();
            std::this_thread::sleep_for(std::chrono::microseconds{100});
        }
        return result.get();
    }
};

/// A terminal that keeps what a command prints: the answer to a peer's command line.
class CaptureTerminal final : public Console::Terminal {
    std::string text_;

protected:
    void onAttach() override {}
    void onDetach() override {}
    Input onPoll() override { return {}; }
    void onWrite(std::string_view text) override { text_ += text; }
    void onPathChanged(std::string) override {}

public:
    std::string take() { return std::exchange(text_, {}); }
};

}
