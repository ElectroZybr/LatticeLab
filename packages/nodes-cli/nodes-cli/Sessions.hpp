#pragma once

#include <algorithm>
#include <chrono>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <cli/Remote.hpp>
#include <lattice-tools/Exception.hpp>
#include <nodes/Node.hpp>

#include "Session.hpp"

namespace NodesCli {

/**
 @brief Other nodes as remotes of the CLI: `/Nodes-cli/session <name>` opens a session on `Node:<name>`.

 Owns outgoing forwarded CLI sessions and cleans them up automatically if a connection or `Nodes`
 branch disappears.
*/
class Sessions final : public Console::Remotes {
public:
    struct Target {
        Lattice::NodeId branch = Lattice::InvalidNodeId;
        Nodes::Node* node = nullptr;
    };

    using Find = std::function<Target(std::string_view name)>;
    using NetworkOf = std::function<Nodes::Network*(Lattice::NodeId branch)>;

    Sessions(Find find, NetworkOf networkOf) : find_(std::move(find)), networkOf_(std::move(networkOf)) {}

    uint64_t open(std::string_view name) override {
        const auto target = find_(name);
        if (!target.node) throw Lattice::Exception<Sessions>("No node '{}': see `nearby` and `connect`", name);
        if (target.node->self()) throw std::runtime_error("this node: its CLI is here");
        target.node->serve();
        const auto link = target.node->link();
        const auto* peer = link ? target.node->network().peer(*link) : nullptr;
        if (!peer || peer->state != Nodes::Network::State::Ready) throw std::runtime_error("the node is not ready");
        const auto id = next_++;
        sessions_[id] = {.branch = target.branch, .link = *link, .opened = std::chrono::steady_clock::now()};
        target.node->network().sendSession(*link, id, Nodes::Network::SessionPart::Open);
        return id;
    }

    void input(uint64_t session, Console::Terminal::Input input) override {
        const auto found = sessions_.find(session);
        if (found == sessions_.end()) return;
        if (auto* network = networkOf_(found->second.branch)) {
            using Part = Nodes::Network::SessionPart;
            const auto link = found->second.link;
            if (input.line) network->sendSession(link, session, Part::Line, SessionWire::text(*input.line));
            if (input.complete) network->sendSession(link, session, Part::Complete, SessionWire::text(*input.complete));
            if (input.closed) network->sendSession(link, session, Part::Close);
        }
        if (input.closed) sessions_.erase(found);
    }

    void deliver(Lattice::NodeId branch, const Nodes::Network::SessionMessage& message) {
        const auto found = sessions_.find(message.session);
        if (found == sessions_.end() || found->second.branch != branch || found->second.link != message.peer) return;
        using Part = Nodes::Network::SessionPart;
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
            if (auto* network = networkOf_(branch)) network->sendSession(message.peer, message.session, Part::Close);
            output = {.kind = Kind::Closed, .text = "the session showed more than was read"};
        }
        if (!found->second.parts.empty() && found->second.parts.back().kind == Kind::Closed) return;
        found->second.parts.push_back(std::move(output));
    }

    std::vector<Console::RemoteOutput> poll(uint64_t session) override {
        using Kind = Console::RemoteOutput::Kind;
        const auto found = sessions_.find(session);
        if (found == sessions_.end()) return {{.kind = Kind::Closed, .text = "no such session"}};
        auto result = std::exchange(found->second.parts, {});
        auto* network = networkOf_(found->second.branch);
        const auto* peer = network ? network->peer(found->second.link) : nullptr;
        bool ended = std::ranges::any_of(result, [](const auto& part) { return part.kind == Kind::Closed; });
        if (!ended && (!peer || peer->state != Nodes::Network::State::Ready)) {
            result.push_back({.kind = Kind::Closed, .text = "the connection to the node is gone"});
            ended = true;
        }
        if (!ended && !found->second.answered &&
            std::chrono::steady_clock::now() - found->second.opened > AnswerTimeout) {
            if (network) network->sendSession(found->second.link, session, Nodes::Network::SessionPart::Close);
            result.push_back({.kind = Kind::Closed, .text = "the node does not answer: it may serve no sessions"});
            ended = true;
        }
        if (ended) sessions_.erase(found);
        return result;
    }

private:
    struct Forwarded {
        Lattice::NodeId branch = Lattice::InvalidNodeId;
        Control::PeerId link = 0;
        std::vector<Console::RemoteOutput> parts;
        bool answered = false;
        std::chrono::steady_clock::time_point opened;
    };

    static constexpr std::chrono::seconds AnswerTimeout{5};
    static constexpr size_t PartsLimit = 4096;

    Find find_;
    NetworkOf networkOf_;
    std::unordered_map<uint64_t, Forwarded> sessions_;
    uint64_t next_ = 1;
};

} // namespace NodesCli
