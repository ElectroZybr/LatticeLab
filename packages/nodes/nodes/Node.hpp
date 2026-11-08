#pragma once

#include <algorithm>
#include <chrono>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Lattice/kernel/Status.hpp>
#include <cli/Terminal.hpp>
#include <lattice-logger/Logger.hpp>
#include <lattice-tools/Param.hpp>
#include <machine/Node.hpp>

#include "Network.hpp"
#include "Session.hpp"
#include "Summary.hpp"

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

    /// A session of the CLI here forwarded to that node: what came back, waiting to be polled.
    struct Forwarded {
        Control::PeerId link = 0;
        std::vector<Console::RemoteOutput> parts;
        /// Nothing came back yet: that node may not serve sessions.
        bool answered = false;
        std::chrono::steady_clock::time_point opened;
    };
    /// A session there unanswered this long ends; one unread past PartsLimit ends too.
    static constexpr std::chrono::seconds AnswerTimeout{5};
    static constexpr size_t PartsLimit = 4096;
    std::unordered_map<uint64_t, Forwarded> sessions_;
    uint64_t nextSession_ = 1;
    std::string allowed_;
    std::chrono::steady_clock::time_point seen_{};
    std::optional<Summary> summary_;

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

    /// What `status` tells: this node, or another as its connection is.
    struct Description {
        enum class Absent { NoKey, Waiting, NotConnected, Failed };
        bool self = false;
        std::string name;
        std::string address;
        std::string key;
        /// Another node without a connection: why; `detail` — the failure.
        std::optional<Absent> absent;
        std::optional<Network::State> state;
        bool incoming = false;
        uint64_t instance = 0;
        std::optional<std::chrono::microseconds> latency;
        /// A failure or a refusal, as the other side or this one said it.
        std::string detail;
    };

    Description describe() {
        if (machine_)
            return {.self = true, .name = network_.name, .address = network_.address(), .key = network_.publicKey()};
        Description result{.address = address, .key = key};
        const auto* peer = this->peer();
        if (!peer) {
            if (const auto shown = status.read(); shown.state == Lattice::Status::State::Failed) {
                result.absent = Description::Absent::Failed;
                result.detail = shown.detail;
            } else
                result.absent = key.empty()       ? Description::Absent::NoKey
                                : address.empty() ? Description::Absent::Waiting
                                                  : Description::Absent::NotConnected;
            return result;
        }
        result.state = peer->state;
        result.incoming = peer->incoming;
        if (peer->state == Network::State::Ready) {
            result.name = peer->handshake.name;
            result.instance = peer->handshake.instance;
        }
        result.latency = peer->latency;
        result.detail = peer->refusal;
        return result;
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

    /// Round trips of a message over the data connection, as databench measured them.
    struct DataBench {
        uint64_t size = 0;
        uint32_t rounds = 0;
        std::chrono::duration<double> roundTrip{};
        /// Bytes per second each way.
        double bandwidth = 0;
    };

    /// The last databench to that node: its bandwidth prices the network edge of the topology.
    std::optional<DataBench> lastBench;

    /// Round trips of `size` bytes over the data connection as that node echoes them: the median and
    /// the bandwidth each way. Waits, serving the network; past the timeout the data connection closes.
    DataBench databench(uint64_t size) {
        if (machine_) throw std::runtime_error("this node: data goes to another one");
        serve();
        const auto id = link();
        if (!id) throw std::runtime_error("the node is not connected");
        // Every operation ends before its buffer goes, also when the connection fails.
        const auto settle = [&](const auto&... results) {
            const auto deadline = std::chrono::steady_clock::now() + timeout;
            while (((results.status() == Async::Completion::Status::Pending) || ...)) {
                network_.serve();
                if (std::chrono::steady_clock::now() > deadline) network_.closeData(key, "timed out");
            }
        };
        auto connected = network_.data(*id);
        settle(connected);
        auto* peer = connected.get();
        const auto rounds =
            uint32_t(std::clamp<uint64_t>((uint64_t{256} << 20) / std::max<uint64_t>(size, 1), 5, 1000));
        auto echoing = network_.echo(*id, size, rounds);
        settle(echoing);
        echoing.get();
        std::vector<std::byte> out(size), back(size);
        for (size_t i = 0; i < size; ++i) out[i] = std::byte(i * 31 + 7);
        std::vector<double> times;
        for (uint32_t round = 0; round < rounds; ++round) {
            const auto start = std::chrono::steady_clock::now();
            auto received = peer->receive(Network::EchoTag, back);
            auto sent = peer->send(Network::EchoTag, out);
            settle(sent, received);
            sent.get();
            received.get();
            times.push_back(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        }
        if (back != out) throw std::runtime_error("the echo came back changed");
        std::ranges::sort(times);
        const auto median = times[times.size() / 2];
        lastBench = DataBench{size, rounds, std::chrono::duration<double>{median}, 2.0 * double(size) / median};
        return *lastBench;
    }

    /// What that node said about itself last; `current` — said over a ready connection, not from before.
    std::optional<Summary> summary(bool& current) {
        current = false;
        const auto id = link();
        const auto* peer = id ? network_.peer(*id) : nullptr;
        if (peer && peer->state == Network::State::Ready && !peer->summary.empty()) try {
                summary_ = Summary::decode(peer->summary);
                current = true;
            } catch (const std::exception&) {}
        return summary_;
    }

    /// A CLI session there: lines and completions go to its CLI, what it shows comes back by
    /// pollSession. Opened over the ready connection; it ends with that connection.
    uint64_t openSession() {
        if (machine_) throw std::runtime_error("this node: its CLI is here");
        serve();
        const auto id = link();
        const auto* peer = id ? network_.peer(*id) : nullptr;
        if (!peer || peer->state != Network::State::Ready) throw std::runtime_error("the node is not ready");
        const auto session = nextSession_++;
        sessions_[session] = {.link = *id, .opened = std::chrono::steady_clock::now()};
        network_.sendSession(*id, session, Network::SessionPart::Open);
        return session;
    }

    /// A typed line, text to complete or the end of the session there.
    void sessionInput(uint64_t session, const Console::Terminal::Input& input) {
        const auto found = sessions_.find(session);
        if (found == sessions_.end()) return;
        using Part = Network::SessionPart;
        const auto link = found->second.link;
        if (input.line) network_.sendSession(link, session, Part::Line, SessionWire::text(*input.line));
        if (input.complete) network_.sendSession(link, session, Part::Complete, SessionWire::text(*input.complete));
        if (input.closed) {
            network_.sendSession(link, session, Part::Close);
            sessions_.erase(found);
        }
    }

    /// Nodes: a part the session there showed.
    void deliver(const Network::SessionMessage& message) {
        const auto found = sessions_.find(message.session);
        if (found == sessions_.end() || found->second.link != message.peer) return;
        using Part = Network::SessionPart;
        using Kind = Console::RemoteOutput::Kind;
        Console::RemoteOutput output;
        try {
            switch (message.part) {
            case Part::Text: output = {.kind = Kind::Text, .text = SessionWire::text(message.body)}; break;
            case Part::Path: output = {.kind = Kind::Path, .text = SessionWire::text(message.body)}; break;
            case Part::Status: output = {.kind = Kind::Status, .text = SessionWire::text(message.body)}; break;
            case Part::Menu: output = {.kind = Kind::Menu, .menu = SessionWire::menu(message.body)}; break;
            case Part::Completion:
                output = {.kind = Kind::Completion, .completion = SessionWire::completion(message.body)};
                break;
            case Part::Closed: output = {.kind = Kind::Closed}; break;
            default: return;
            }
        } catch (const std::exception&) {
            output = {.kind = Kind::Closed, .text = "the node sent a broken session part"};
        }
        found->second.answered = true;
        if (found->second.parts.size() >= PartsLimit) {
            network_.sendSession(message.peer, message.session, Part::Close);
            output = {.kind = Kind::Closed, .text = "the session showed more than was read"};
        }
        if (!found->second.parts.empty() && found->second.parts.back().kind == Kind::Closed) return;
        found->second.parts.push_back(std::move(output));
    }

    /// What came back since the last poll; Closed ends the session, also when the link is gone.
    std::vector<Console::RemoteOutput> pollSession(uint64_t session) {
        using Kind = Console::RemoteOutput::Kind;
        const auto found = sessions_.find(session);
        if (found == sessions_.end()) return {{.kind = Kind::Closed, .text = "no such session"}};
        auto result = std::exchange(found->second.parts, {});
        const auto* peer = network_.peer(found->second.link);
        bool ended = std::ranges::any_of(result, [](const auto& part) { return part.kind == Kind::Closed; });
        if (!ended && (!peer || peer->state != Network::State::Ready)) {
            result.push_back({.kind = Kind::Closed, .text = "the connection to the node is gone"});
            ended = true;
        }
        if (!ended && !found->second.answered &&
            std::chrono::steady_clock::now() - found->second.opened > AnswerTimeout) {
            network_.sendSession(found->second.link, session, Network::SessionPart::Close);
            result.push_back({.kind = Kind::Closed, .text = "the node does not answer: it may serve no sessions"});
            ended = true;
        }
        if (ended) sessions_.erase(found);
        return result;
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
