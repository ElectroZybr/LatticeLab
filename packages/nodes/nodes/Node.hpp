#pragma once

#include <chrono>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <Lattice/kernel/Status.hpp>
#include <cli/Terminal.hpp>
#include <lattice-logger/Logger.hpp>
#include <lattice-tools/Param.hpp>
#include <machine/Node.hpp>

#include "Network.hpp"

namespace Nodes {

/// A node of the network, this machine or another one: the same in the tree, with its
/// devices as children. This one is described by lattice-sysinfo and runs its commands here;
/// another one is known by its key — connections from it are accepted, and with an address it
/// is connected to as well, either connection carrying the commands.
class Node {
    Network& network_;
    std::unique_ptr<Machine::Node> machine_;
    Control::PeerId outgoing_ = 0;
    /// Where `outgoing_` goes: a new address replaces the connection.
    std::string connected_;
    bool trustChanged_ = false;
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

    const Network::Peer* peer() const {
        const auto id = link();
        return id ? network_.peer(*id) : nullptr;
    }

public:
    /// Another node: where it listens (none — it only connects here) and its public key.
    std::string address;
    std::string key;
    std::chrono::milliseconds timeout{5000};
    /// How far another node is trusted: `trust` — known, with its file; `once` — until this node
    /// stops; `reject` — it goes. Empty while it asks: the answer is a pending choice.
    std::string trust = "trust";
    /// Another node: the state of its best connection, the round trip of its ping; this one — `self`.
    Lattice::Status status;

    /// This machine.
    Node(Network& network, std::unique_ptr<Machine::Node> machine) : network_(network), machine_(std::move(machine)) {
        status.set(Lattice::Status::State::Ready, "self");
    }
    /// Another node, known by its key.
    explicit Node(Network& network) : network_(network) {}
    ~Node() {
        if (!allowed_.empty()) network_.release(allowed_);
        if (outgoing_) network_.disconnect(outgoing_);
    }
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;

    bool self() const noexcept { return machine_ != nullptr; }
    /// This machine's description and the events its devices deliver to; none for another node.
    Machine::Node* machine() noexcept { return machine_.get(); }

    bool asking() const noexcept { return !machine_ && trust.empty(); }

    /// A new trust: the answer of a node that asks goes to the network; the file follows in compose.
    Lattice::ParamResult setTrust(const std::string& choice) {
        if (choice == trust) return {};
        if (asking()) {
            const auto answer = choice == "trust"  ? Network::Answer::Trust
                                : choice == "once" ? Network::Answer::Once
                                                   : Network::Answer::Reject;
            try {
                network_.answer(key, answer);
                // Claimed at once: an accepted node is no stranger to be adopted again.
                if (answer != Network::Answer::Reject) {
                    network_.claim(key);
                    allowed_ = key;
                }
            } catch (const std::exception& failure) {
                return Lattice::reject(Lattice::ParamError::Invalid, failure.what());
            }
        }
        // A known node rejected: its live connections go too, or it would be adopted again.
        else if (choice == "reject") {
            network_.revoke(key);
            allowed_.clear();
        }
        trust = choice;
        trustChanged_ = true;
        return {};
    }
    /// The trust changed since the last call: its file is written or removed.
    bool takeTrustChange() noexcept { return std::exchange(trustChanged_, false); }

    void serve() {
        if (machine_) return machine_->serve();
        if (key.empty()) return;
        // Not trusted: its key is not allowed here and it is not connected to; its request shows.
        if (asking() || trust == "reject") {
            if (!allowed_.empty()) network_.release(allowed_);
            allowed_.clear();
            return report();
        }
        if (allowed_ != key) {
            if (!allowed_.empty()) network_.release(allowed_);
            allowed_.clear();
            try {
                network_.claim(key);
            } catch (const std::exception& failure) { return refuse(failure.what()); }
            allowed_ = key;
        }
        // Not reached where it was: its beacon says where it is now.
        const auto* ours = outgoing_ ? network_.peer(outgoing_) : nullptr;
        if (!ours || ours->state != Network::State::Ready)
            if (const auto heard = network_.heard(key); heard && *heard != address) address = *heard;
        if (outgoing_ && address != connected_) {
            network_.disconnect(outgoing_);
            outgoing_ = 0;
        }
        if (!outgoing_ && !address.empty()) try {
                outgoing_ = network_.connect(address, key);
                connected_ = address;
            } catch (const std::exception& failure) { return refuse(failure.what()); }
        report();
    }

    /// The node's status from its link: every answer is a sign of life with the latest round trip.
    void report() {
        using State = Lattice::Status::State;
        const auto* peer = this->peer();
        if (!peer) {
            const auto now = status.read();
            // Without an address there is nothing to try: it is offline until it connects here.
            const auto waiting = address.empty() ? State::Offline : State::Connecting;
            if (now.state != waiting && now.state != State::Lost && now.state != State::Left) status.set(waiting);
            return;
        }
        constexpr State states[] = {State::Connecting, State::Ready,   State::Failed,    State::Lost,
                                    State::Left,       State::Offline, State::Connecting};
        const auto state = states[size_t(peer->state)];
        const auto shown = status.read();
        const auto detail = peer->state == Network::State::Refused  ? "refused: " + peer->refusal
                            : peer->state == Network::State::Asking ? peer->refusal
                                                                    : std::string{};
        if (shown.state != state || shown.detail != detail) status.set(state, detail);
        if (state == State::Ready && peer->seen != seen_) {
            seen_ = peer->seen;
            status.touch(peer->latency ? std::optional<std::chrono::nanoseconds>{*peer->latency} : std::nullopt);
        }
    }

    std::string describe() {
        if (machine_) return std::format("self {} {}, key {}", network_.name, network_.address(), network_.publicKey());
        const auto* peer = this->peer();
        if (!peer) {
            if (const auto shown = status.read(); shown.state == Lattice::Status::State::Failed) return shown.detail;
            return key.empty() ? "no key" : address.empty() ? "waiting for it to connect" : "not connected";
        }
        auto text =
            std::format("{} {}", Network::stateName(peer->state), peer->incoming ? "(it connected here)" : address);
        if (peer->state == Network::State::Ready)
            text += std::format(", {} (instance {:x})", peer->handshake.name, peer->handshake.instance);
        if (peer->latency) text += std::format(", round trip {} µs", peer->latency->count());
        if (!peer->refusal.empty()) text += ": " + peer->refusal;
        return text;
    }

    /// Shows `text` in the log of that node; does not wait.
    void message(const std::string& text) {
        if (machine_) return Logger::info("Nodes", "{}: {}", network_.name, text);
        serve();
        const auto id = link();
        if (!id || !network_.message(*id, text)) throw std::runtime_error("the node is not ready");
    }

    /// Output of `line` run on that node; another one waits up to the timeout, serving the network meanwhile.
    std::string exec(std::string line) {
        if (machine_) return network_.run(line);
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

private:
    void refuse(const std::string& reason) {
        if (const auto shown = status.read(); shown.state != Lattice::Status::State::Failed || shown.detail != reason)
            status.set(Lattice::Status::State::Failed, reason);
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
