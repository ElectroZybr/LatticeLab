#include <algorithm>
#include <format>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Lattice/Composition.hpp>
#include <cli/CLI.hpp>
#include <cli/Command.hpp>
#include <lattice-logger/Logger.hpp>
#include <nodes/Network.hpp>
#include <nodes/Node.hpp>
#include <nodes-cli/Session.hpp>
#include <nodes-cli/Sessions.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Nodes-cli",
    .name = "Nodes CLI",
    .description = "Remote CLI command execution and interactive sessions over Nodes",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Nodes", .min = {1, 0, 0}}, {.id = "CLI", .min = {1, 0, 0}}},
};

namespace {

auto composeSessionTerminal(Lattice::NodeBuild& slot) {
    return slot.construct<NodesCli::ChannelTerminal, Console::Terminal>();
}

/// Wires active `Nodes::Network` branches to local CLI command execution and interactive sessions.
class Bridge {
public:
    static constexpr size_t SessionsPerPeer = 8;

    Bridge(Lattice::ExportsView exports, Lattice::TreeView tree, Lattice::TreeControl control, Lattice::NodeId top,
           Lattice::Focus<Console::CLI> cli)
        : exports_(exports), tree_(tree), control_(control), top_(top), cli_(cli),
          commands_(std::make_shared<Console::CommandDispatcher>()),
          sessions_([this](std::string_view name) { return findRemote(name); },
                    [this](Lattice::NodeId branch) -> Nodes::Network* {
                        const auto found = networks_.find(branch);
                        return found != networks_.end() ? found->second : nullptr;
                    }) {
        commands_->setExports(exports_);
        commands_->setTree(tree_);
    }

    NodesCli::Sessions& sessions() noexcept { return sessions_; }

    void syncNetworks(const std::vector<Lattice::NodeConfigure::Entry<Nodes::Network>>& entries) {
        std::unordered_map<Lattice::NodeId, Nodes::Network*> next;
        next.reserve(entries.size());
        for (const auto& entry : entries) {
            if (!entry.object) continue;
            const auto id = entry.node.id();
            next.emplace(id, entry.object);
            if (!networks_.contains(id)) attach(*entry.object);
        }
        for (const auto& [oldId, _] : networks_)
            if (!next.contains(oldId)) removeTerminalsFor(oldId);
        networks_ = std::move(next);
    }

    void serve() {
        for (const auto& [branch, network] : networks_) serveNetwork(branch, *network);
    }

    void retire() {
        if (auto* target = cli_.get()) target->forget(sessions_);
        for (const auto& [branch, network] : networks_) {
            if (tree_.contains(branch)) {
                network->setRun({});
                for (const auto& [node, terminal] : terminals(branch)) {
                    network->sendSession(terminal->peer, terminal->session, Nodes::Network::SessionPart::Closed);
                    removeTerminal(node);
                }
            } else {
                removeTerminalsFor(branch);
            }
        }
        networks_.clear();
    }

    void openSession(Lattice::ActionContext& context, std::string node) {
        auto* target = cli_.get();
        if (!target) throw std::runtime_error("no CLI here to open a session from");
        target->openSession(context, sessions_, std::move(node));
    }

private:
    void attach(Nodes::Network& network) {
        network.setRun([commands = commands_, tree = tree_, top = top_](std::string_view line) {
            NodesCli::CaptureTerminal terminal;
            terminal.attach();
            terminal.setCurrent(top, tree.path(top));
            commands->execute(terminal, line);
            return terminal.take();
        });
    }

    NodesCli::Sessions::Target findRemote(std::string_view name) const {
        std::string_view branchFilter;
        std::string_view nodeName = name;
        if (const auto slash = name.find('/'); slash != std::string_view::npos) {
            branchFilter = name.substr(0, slash);
            nodeName = name.substr(slash + 1);
        }
        std::vector<std::pair<NodesCli::Sessions::Target, std::string>> matches;
        for (const auto& [branch, _] : networks_) {
            const auto branchName = tree_.info(branch).name;
            if (!branchFilter.empty() && branchName != branchFilter) continue;
            for (const auto child : tree_.children(branch)) {
                const auto info = tree_.info(child);
                if (info.state != Lattice::NodeState::Active || info.name != nodeName) continue;
                auto ref = control_.resolve<Nodes::Node>(child);
                auto* found = ref.get();
                if (found && !found->self()) matches.push_back({{branch, found}, std::string{branchName}});
                break;
            }
        }
        if (matches.empty()) return {};
        if (matches.size() == 1) return matches.front().first;
        std::string qualified;
        for (size_t i = 0; i < matches.size(); ++i) {
            if (i != 0) qualified += ", ";
            qualified += std::format("{}/{}", matches[i].second, nodeName);
        }
        throw Lattice::Exception<NodesCli::Sessions>("Node '{}' matches multiple branches ({}); specify <branch>/{}",
                                                     nodeName, qualified, nodeName);
    }

    std::vector<std::pair<Lattice::NodeId, NodesCli::ChannelTerminal*>> terminals(Lattice::NodeId networkId) const {
        std::vector<std::pair<Lattice::NodeId, NodesCli::ChannelTerminal*>> result;
        const auto branch = cli_.id();
        if (branch == Lattice::InvalidNodeId || !tree_.contains(branch)) return result;
        for (const auto child : tree_.children(branch)) {
            auto ref = control_.resolve<NodesCli::ChannelTerminal>(child);
            if (auto* terminal = ref.get(); terminal && terminal->networkId == networkId)
                result.emplace_back(child, terminal);
        }
        return result;
    }

    void removeTerminal(Lattice::NodeId node) const {
        const auto parent = tree_.parent(node);
        if (parent != Lattice::InvalidNodeId && tree_.contains(parent) &&
            tree_.info(parent).state == Lattice::NodeState::Active)
            control_.remove(node);
    }

    void removeTerminalsFor(Lattice::NodeId networkId) const {
        for (const auto& [node, _] : terminals(networkId)) removeTerminal(node);
    }

    static void refuseSession(Nodes::Network& network, const Nodes::Network::SessionMessage& message,
                              std::string_view why) {
        network.sendSession(message.peer, message.session, Nodes::Network::SessionPart::Text,
                            NodesCli::SessionWire::text(std::format("{}\n", why)));
        network.sendSession(message.peer, message.session, Nodes::Network::SessionPart::Closed);
    }

    void serveNetwork(Lattice::NodeId networkId, Nodes::Network& network) {
        using Part = Nodes::Network::SessionPart;
        for (auto& message : network.sessionMessages()) {
            if (message.part >= Part::Text) {
                sessions_.deliver(networkId, message);
                continue;
            }
            const auto open = terminals(networkId);
            const auto found = std::ranges::find_if(open, [&](const auto& entry) {
                return entry.second->peer == message.peer && entry.second->session == message.session;
            });
            if (found != open.end()) {
                try {
                    found->second->receive(message.part, message.body);
                } catch (const std::exception&) {
                    refuseSession(network, message, "a broken session part: the session ends");
                    removeTerminal(found->first);
                }
                continue;
            }
            if (message.part != Part::Open) continue;
            const auto branch = cli_.id();
            if (branch == Lattice::InvalidNodeId) {
                refuseSession(network, message, "no CLI on this node");
                continue;
            }
            if (std::ranges::count_if(open, [&](const auto& entry) { return entry.second->peer == message.peer; }) >=
                SessionsPerPeer) {
                refuseSession(network, message,
                              std::format("{} sessions are open from there already", SessionsPerPeer));
                continue;
            }
            const auto* peer = network.peer(message.peer);
            const auto who = peer && !peer->handshake.name.empty() ? peer->handshake.name : std::string{"node"};
            std::string name;
            const auto hasName = [&](std::string_view candidate) {
                for (const auto child : tree_.children(branch))
                    if (tree_.info(child).name == candidate) return true;
                return false;
            };
            for (size_t n = 1; name.empty() || hasName(name); ++n) name = std::format("{}-{}", who, n);
            try {
                const auto node = control_.add(branch, "Nodes-cli::Session", name);
                auto terminal = control_.resolve<NodesCli::ChannelTerminal>(node);
                terminal->networkId = networkId;
                terminal->peer = message.peer;
                terminal->session = message.session;
            } catch (const std::exception& failure) {
                refuseSession(network, message, failure.what());
                continue;
            }
            Logger::info("Nodes-cli", "{} opened a session here", who);
        }
        for (const auto& [node, terminal] : terminals(networkId)) {
            bool closed = false;
            for (auto& [part, body] : terminal->take()) {
                closed |= part == Part::Closed;
                network.sendSession(terminal->peer, terminal->session, part, body);
            }
            const auto* peer = network.peer(terminal->peer);
            if (closed || !peer || peer->state != Nodes::Network::State::Ready) removeTerminal(node);
        }
    }

    Lattice::ExportsView exports_;
    Lattice::TreeView tree_;
    Lattice::TreeControl control_;
    Lattice::NodeId top_;
    Lattice::Focus<Console::CLI> cli_;
    std::shared_ptr<Console::CommandDispatcher> commands_;
    NodesCli::Sessions sessions_;
    std::unordered_map<Lattice::NodeId, Nodes::Network*> networks_;
};

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) { pkg.impl<Console::Terminal, composeSessionTerminal>("Session"); }

extern "C" void compose(Lattice::NodeBuild root) {
    auto tree = root.tree();
    const auto top = tree.root(root.id());
    auto cli = root.focus<Console::CLI>();
    auto bridge = root.construct<Bridge>(root.exports(), tree, root.treeControl(), top, cli);
    bridge.onMaintain([](Bridge& self) { self.serve(); });
    bridge.onRetire([](Bridge& self) { self.retire(); });
    bridge.action("session",
                  [](Bridge& self, Lattice::ActionContext& context, std::string node) {
                      self.openSession(context, std::move(node));
                  },
                  {"node"});
}

extern "C" void configure(Lattice::NodeConfigure root) {
    auto* bridge = root.self<Bridge>();
    if (!bridge) return;
    bridge->syncNetworks(root.candidateNodes<Nodes::Network>());
}
