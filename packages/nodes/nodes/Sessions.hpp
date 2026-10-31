#pragma once

#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <cli/Remote.hpp>
#include <lattice-tools/Exception.hpp>

#include "Node.hpp"

namespace Nodes {

/**
 @brief Other nodes as remotes of the CLI: `session <name>` opens a session on the node `Node:<name>`.

 Lives in the branch of nodes and goes with it; a session whose node is gone ends.
*/
class Sessions final : public Console::Remotes {
public:
    /// The other node named `name`; nullptr — none.
    using Find = std::function<Node*(std::string_view name)>;

    explicit Sessions(Find find) : find_(std::move(find)) {}

    uint64_t open(std::string_view name) override {
        auto* node = find_(name);
        if (!node) throw Lattice::Exception<Sessions>("No node '{}': see `nearby` and `connect`", name);
        const auto id = next_++;
        open_[id] = {std::string{name}, node->openSession()};
        return id;
    }

    void input(uint64_t session, Console::Terminal::Input input) override {
        const auto found = open_.find(session);
        if (found == open_.end()) return;
        if (auto* node = find_(found->second.node)) node->sessionInput(found->second.there, input);
        if (input.closed) open_.erase(found);
    }

    std::vector<Console::RemoteOutput> poll(uint64_t session) override {
        using Kind = Console::RemoteOutput::Kind;
        const auto found = open_.find(session);
        auto* node = found == open_.end() ? nullptr : find_(found->second.node);
        if (!node) {
            if (found != open_.end()) open_.erase(found);
            return {{.kind = Kind::Closed, .text = "the node is gone"}};
        }
        auto result = node->pollSession(found->second.there);
        if (std::ranges::any_of(result, [](const auto& part) { return part.kind == Kind::Closed; })) open_.erase(found);
        return result;
    }

private:
    struct Open {
        std::string node;
        uint64_t there = 0;
    };
    Find find_;
    std::unordered_map<uint64_t, Open> open_;
    uint64_t next_ = 1;
};

}
