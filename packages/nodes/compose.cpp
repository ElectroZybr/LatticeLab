#include <algorithm>
#include <charconv>
#include <chrono>
#include <format>
#include <memory>

#include <Lattice/Composition.hpp>
#include <cli/CLI.hpp>
#include <cli/Command.hpp>
#include <lattice-logger/Logger.hpp>
#include <lattice-tools/TreeFormatter.hpp>
#include <machine/CpuDevice.hpp>
#include <machine/Node.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <nodes/KnownNodes.hpp>
#include <nodes/Network.hpp>
#include <nodes/Node.hpp>
#include <nodes/Session.hpp>
#include <nodes/Sessions.hpp>
#include <nodes/Summary.hpp>

namespace {

// The cores of the machine with a logical CPU in `node`: threads of one core share it.
size_t coresOf(const Lattice::SystemInfo::MachineInfo& machine, const Lattice::SystemInfo::MemoryNodeInfo& node) {
    size_t cores = 0;
    for (const auto& processor : machine.processors)
        for (const auto& core : processor.cores)
            if (node.logicalCpus.empty() || std::ranges::any_of(core.logicalCpus, [&](uint32_t cpu) {
                    return std::ranges::find(node.logicalCpus, cpu) != node.logicalCpus.end();
                }))
                ++cores;
    return cores;
}

// A device serves its memory every maintain: deliveries and the device's completions (a GPU
// copy starts and finishes only there). It goes after its consumers: it closes the transport
// into its memory and serves it until drained — maintain no longer serves a retiring node.
template<class Device>
void serveMemory(Lattice::ObjectBuild<Device>& device) {
    device.onMaintain([](Device& self) { self.memory().serve(); });
    device.onRetire([](Device& self) { self.memory().close(); });
    device.readyToDestroy([self = device.ref()](const Device&) {
        self->memory().serve();
        return self->memory().drain().status() != Async::Completion::Status::Pending;
    });
}

// `1048576`, `64K`, `1M`, `1G` (binary) → bytes.
uint64_t bytesOf(std::string_view text) {
    uint64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    std::string_view suffix{end, text.data() + text.size()};
    const auto shift = suffix.empty() ? 0 : suffix == "K" ? 10 : suffix == "M" ? 20 : suffix == "G" ? 30 : -1;
    if (error != std::errc{} || shift < 0)
        throw std::runtime_error(std::format("'{}' is not a size: 1048576, 64K, 1M", text));
    return value << shift;
}

// What every node shows, this one or another: its status, a message to its log, a command line run there.
void exportNode(Lattice::ObjectBuild<Nodes::Node>& node) {
    node.onMaintain([](Nodes::Node& self) { self.serve(); });
    node.status(node->status);
    node.action("status", [](Nodes::Node& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{self.describe()});
    });
    node.action<std::string>(
        "message", [](Nodes::Node& self, Lattice::ActionContext&, std::string text) { self.message(text); }, {"text"});
    node.action<std::string>("exec",
                             [](Nodes::Node& self, Lattice::ActionContext& context, std::string command) {
                                 context.emit(Lattice::Value{self.exec(std::move(command))});
                             },
                             {"command"});
    node.action<std::string>("databench",
                             [](Nodes::Node& self, Lattice::ActionContext& context, std::string size) {
                                 context.emit(Lattice::Value{self.databench(bytesOf(size))});
                             },
                             {"size"});
}

// What this node says about itself: its devices as they are now.
Nodes::Summary describe(Lattice::NodeSystem& runtime, Lattice::NodeId self) {
    Nodes::Summary summary;
    const auto cpuType = runtime.blueprints.find<Machine::CpuDevice>();
    const auto gpuType = runtime.blueprints.find<Machine::GpuDevice>();
    for (const auto child : runtime.registry.children(self)) {
        Nodes::Summary::Device device{.name = runtime.registry.require(child).name};
        Lattice::Status::Snapshot status;
        if (auto* cpu = cpuType == Lattice::InvalidBlueprintId
                            ? nullptr
                            : static_cast<Machine::CpuDevice*>(runtime.factory.resolve(child, cpuType))) {
            device.resources = std::format("{} threads, {} cores", cpu->pool().threads(), cpu->pool().cores());
            status = cpu->status.read();
        } else if (auto* gpu = gpuType == Lattice::InvalidBlueprintId
                                   ? nullptr
                                   : static_cast<Machine::GpuDevice*>(runtime.factory.resolve(child, gpuType))) {
            device.resources = gpu->adapter();
            status = gpu->status.read();
        } else
            continue;
        device.state = status.state;
        device.detail = status.detail;
        summary.devices.push_back(std::move(device));
    }
    return summary;
}

// A state as `nodes` shows it: `● up`, `● lost: device reset`; up with a detail is a role (`host`).
std::string stateMark(Lattice::Status::State state, std::string_view detail) {
    using State = Lattice::Status::State;
    if (state == State::Ready) return detail.empty() ? "<ok>● up</>" : std::format("<a2>{}</>", detail);
    const auto color = state == State::Lost || state == State::Failed    ? "err"
                       : state == State::Left || state == State::Offline ? "mut"
                                                                         : "a2";
    auto mark = std::format("<{}>● {}", color, Lattice::Status::name(state));
    if (!detail.empty()) mark += std::format(": {}", detail);
    return mark + "</>";
}

void addDevices(Lattice::TreeFormatter::TreeNode& node, const Nodes::Summary& summary, bool current) {
    for (const auto& device : summary.devices) {
        auto line = std::format("{}  <mut>{}</>", device.name, device.resources);
        // Not said now: what it was when the node was last up.
        if (current) line += "  " + stateMark(device.state, device.detail);
        node.node(line);
    }
}

// This machine: the node and its devices. Consumers mount a device by its type (CpuDevice,
// GpuDevice) for local access.
auto composeSelf(NodeBuild& slot) {
    auto node = slot.construct<Nodes::Node>(slot.mount<Nodes::Network>().ref(), std::make_unique<Machine::Node>());
    exportNode(node);
    auto& machine = *node->machine();

    // One CPU device per NUMA node; the first is the host's.
    auto numa = machine.info().memory.nodes;
    if (numa.empty()) numa.emplace_back();
    uint64_t domain = 1;
    for (size_t i = 0; i < numa.size(); ++i) {
        auto cpu =
            slot.emplaceShared<Machine::CpuDevice>(std::format("cpu{}", i), numa[i], Transfer::DomainId{domain++},
                                                   machine.events(), i == 0, coresOf(machine.info(), numa[i]));
        cpu.action("pool", [](Machine::CpuDevice& self, Lattice::ActionContext& context) {
            context.emit(
                Lattice::Value{std::format("{} threads, {} cores", self.pool().threads(), self.pool().cores())});
        });
        cpu.status(cpu->status);
        serveMemory(cpu);
    }

    // GPUs share one instance of the process: the adapters come from it.
    auto gpuInstance = std::make_shared<Wgpu::Instance>();
    auto gpu =
        slot.emplaceShared<Machine::GpuDevice>("gpu0", gpuInstance, Transfer::DomainId{domain++}, machine.events());
    gpu.action("adapter", [](Machine::GpuDevice& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{self.adapter()});
    });
    gpu.action("resources", [](Machine::GpuDevice& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{self.device().resources().report()});
    });
    gpu.status(gpu->status);
    serveMemory(gpu);
    return node;
}

// Another node: its address, its key and how far it is trusted.
template<bool Asking>
auto composeOther(NodeBuild& slot) {
    auto node = slot.construct<Nodes::Node>(slot.mount<Nodes::Network>().ref());
    node.param("address", node->address);
    node.param("key", node->key);
    auto trust = node.param("trust", node->trust)
                     .choices({"reject", "once", "trust"})
                     .setter([self = node.ref()](const std::string& choice) { return self->setTrust(choice); });
    // A node that asks: its trust is a question of the kernel until someone answers it.
    if constexpr (Asking) {
        node->trust.clear();
        trust.awaits();
    }
    exportNode(node);
    return node;
}

// `connect` and a file build a known node; a node not trusted here that connected builds one that asks.
auto composeRemote(NodeBuild& slot) { return composeOther<false>(slot); }
auto composeAsking(NodeBuild& slot) { return composeOther<true>(slot); }

// The terminal of a session another node opened here; Nodes sets its peer and number.
auto composeSessionTerminal(NodeBuild& slot) { return slot.construct<Nodes::ChannelTerminal, Console::Terminal>(); }

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Nodes::Node, composeSelf>("Self"),
    Lattice::implementation<Nodes::Node, composeRemote>("Remote"),
    Lattice::implementation<Nodes::Node, composeAsking>("Asking"),
    Lattice::implementation<Console::Terminal, composeSessionTerminal>("Session"),
};

}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Nodes",
    .version = {1, 0, 0},
    .dependencies = {{.id = "StdIo", .min = {1, 0, 0}}},
    .implementations = implementations,
};

// The network of nodes: this machine and the others, each a Node with its devices.
namespace {
// The instance of the branch: empty for the node of the machine (`Nodes = "on"`).
std::string branchInstance(NodeBuild& root) {
    const auto name = root.name();
    return name == "Nodes" ? std::string{} : std::string{name};
}
}

extern "C" void compose(NodeBuild root) {
    // The network of nodes: a peer's command line runs here as if typed in this CLI.
    auto exports = root.exports();
    auto tree = root.tree();
    auto commands = std::make_shared<Console::CommandDispatcher>();
    commands->setExports(exports);
    commands->setTree(tree);
    const auto top = tree.root(root.id());
    // The node of the machine: `user/nodes`, its name from there or the machine's. Another instance
    // of the branch (`Nodes.second = "on"`) is another node: its own directory, name and any free port.
    const auto instance = branchInstance(root);
    auto known = instance.empty()
                     ? root.emplace<Nodes::KnownNodes>("known", root.mount<IOSubsystem>().ref())
                     : root.emplace<Nodes::KnownNodes>("known", root.mount<IOSubsystem>().ref(),
                                                       std::format("user/nodes/{}", instance), "tcp://*:*", instance);
    auto* runtime = known.ref().runtime();
    std::vector<std::string> failures;
    known->prepare(failures);
    const auto name = known->name(failures);
    for (const auto& failure : failures) Logger::warning("Nodes", "{}", failure);
    auto network = root.constructShared<Nodes::Network>(
        name, std::vector<Control::PackageVersion>{{"Nodes", 1, 0, 0}},
        [commands, tree, top](std::string_view line) {
            Nodes::CaptureTerminal terminal;
            terminal.attach();
            terminal.setCurrent(top, tree.path(top));
            commands->execute(terminal, line);
            return terminal.take();
        },
        [known = known.ref()] { return known->keys(); });
    network->onMessage = [](const Nodes::Network::Peer& peer, const std::string& text) {
        Logger::info("Nodes", "{}: {}", peer.handshake.name, text);
    };
    network->onState = [](const Nodes::Network::Peer& peer, Nodes::Network::State state) {
        const auto who = peer.handshake.name.empty() ? peer.address : peer.handshake.name;
        if (state == Nodes::Network::State::Refused)
            Logger::warning("Nodes", "{} refused: {}", who, peer.refusal);
        else
            Logger::info("Nodes", "{} {}", who, Nodes::Network::stateName(state));
    };
    network.param("listen", network->listen);
    network.param("encrypt", network->encrypt);
    network.param("beacon", network->beacon);
    network.param("data", network->dataPort);

    // A file of the directory is the configuration of one node: its keys are the node's exports.
    const auto apply = [exports, branch = root.id()](Lattice::NodeId node, const Lattice::Object& values,
                                                     std::string_view origin) {
        for (const auto& [param, value] : values) {
            // The name named the node when it was built.
            if (node == branch && param == "name") continue;
            const auto target = exports.resolve(exports.role(param), node);
            if (!target)
                Logger::warning("Nodes", "{}: '{}' is not a param here", origin, param);
            else if (const auto result = exports.set(target, value); !result)
                Logger::warning("Nodes", "{}: {}: {}", origin, param, result.rejection().message);
        }
    };
    // A remote node is a child built from the implementation, under a name no other node holds.
    const auto addRemote = [runtime, branch = root.id(), apply](std::string name, const Lattice::Object& values,
                                                                std::string_view origin,
                                                                std::string_view implementation = "Nodes::Remote") {
        const auto type = runtime->blueprints.id<Nodes::Node>();
        const auto base = name.empty() ? std::string{"node"} : name;
        name = base;
        for (size_t n = 2; runtime->registry.find(name, branch, type) != Lattice::InvalidNodeId; ++n)
            name = std::format("{}-{}", base, n);
        const auto node = runtime->builder.add(branch, runtime->blueprints.resolve(implementation), name);
        apply(node, values, origin);
        return std::pair{node, name};
    };
    // Other nodes, as the registry holds them: no list of our own.
    const auto others = [runtime, branch = root.id()] {
        std::vector<std::pair<Lattice::NodeId, Nodes::Node*>> result;
        const auto type = runtime->blueprints.id<Nodes::Node>();
        for (const auto child : runtime->registry.children(branch))
            if (auto* node = static_cast<Nodes::Node*>(runtime->factory.resolve(child, type)); node && !node->self())
                result.emplace_back(child, node);
        return result;
    };
    // `session <name>`: the CLI's terminal goes to the other node of that name.
    auto sessions =
        root.emplace<Nodes::Sessions>("sessions", [runtime, branch = root.id()](std::string_view name) -> Nodes::Node* {
            const auto type = runtime->blueprints.id<Nodes::Node>();
            const auto node = runtime->registry.find(name, branch, type);
            auto* found = node == Lattice::InvalidNodeId
                              ? nullptr
                              : static_cast<Nodes::Node*>(runtime->factory.resolve(node, type));
            return found && !found->self() ? found : nullptr;
        });
    // Sessions other nodes opened here: a terminal each in the branch of the CLI, served like the local one.
    const auto cli = root.focus<Console::CLI>();
    const auto terminals = [runtime, cli, network = network.get()] {
        std::vector<std::pair<Lattice::NodeId, Nodes::ChannelTerminal*>> result;
        const auto branch = cli.id();
        const auto type = runtime->blueprints.find<Nodes::ChannelTerminal>();
        if (branch == Lattice::InvalidNodeId || type == Lattice::InvalidBlueprintId) return result;
        for (const auto child : runtime->registry.children(branch))
            if (auto* terminal = static_cast<Nodes::ChannelTerminal*>(runtime->factory.resolve(child, type));
                terminal && terminal->network == network)
                result.emplace_back(child, terminal);
        return result;
    };
    const auto removeTerminal = [runtime](Lattice::NodeId node) {
        const auto parent = runtime->registry.require(node).parent;
        // A retiring CLI takes its terminals itself.
        if (runtime->registry.require(parent).state == Lattice::NodeState::Active) runtime->builder.del(parent, node);
    };
    const auto refuseSession = [](Nodes::Network& self, const Nodes::Network::SessionMessage& message,
                                  std::string_view why) {
        self.sendSession(message.peer, message.session, Nodes::Network::SessionPart::Text,
                         Nodes::SessionWire::text(std::format("{}\n", why)));
        self.sendSession(message.peer, message.session, Nodes::Network::SessionPart::Closed);
    };
    // A peer opens a few sessions at most: the network does not fill the tree.
    constexpr size_t SessionsPerPeer = 8;
    // Called by the maintain of the network after serve(): an object has one maintain.
    const auto serveSessions = [cli, terminals, removeTerminal, refuseSession, others, runtime,
                                SessionsPerPeer](Nodes::Network& self) {
        using Part = Nodes::Network::SessionPart;
        for (auto& message : self.sessionMessages()) {
            // What a session of ours there showed: to the node it runs on.
            if (message.part >= Part::Text) {
                const auto* peer = self.peer(message.peer);
                for (const auto& [id, node] : others())
                    if (peer && node->key == peer->key) node->deliver(message);
                continue;
            }
            const auto open = terminals();
            const auto found = std::ranges::find_if(open, [&](const auto& entry) {
                return entry.second->peer == message.peer && entry.second->session == message.session;
            });
            if (found != open.end()) {
                try {
                    found->second->receive(message.part, message.body);
                } catch (const std::exception&) {
                    refuseSession(self, message, "a broken session part: the session ends");
                    removeTerminal(found->first);
                }
                continue;
            }
            if (message.part != Part::Open) continue;
            const auto branch = cli.id();
            if (branch == Lattice::InvalidNodeId) {
                refuseSession(self, message, "no CLI on this node");
                continue;
            }
            if (std::ranges::count_if(open, [&](const auto& entry) { return entry.second->peer == message.peer; }) >=
                SessionsPerPeer) {
                refuseSession(self, message, std::format("{} sessions are open from there already", SessionsPerPeer));
                continue;
            }
            const auto* peer = self.peer(message.peer);
            const auto who = peer && !peer->handshake.name.empty() ? peer->handshake.name : std::string{"node"};
            // Two nodes may share a name: the terminal takes the first free number.
            const auto type = runtime->blueprints.id<Console::Terminal>();
            std::string name;
            for (size_t n = 1; name.empty() || runtime->registry.find(name, branch, type) != Lattice::InvalidNodeId;
                 ++n)
                name = std::format("{}-{}", who, n);
            try {
                const auto node = runtime->builder.add(branch, runtime->blueprints.resolve("Nodes::Session"), name);
                auto* terminal = static_cast<Nodes::ChannelTerminal*>(
                    runtime->factory.resolve(node, runtime->blueprints.id<Nodes::ChannelTerminal>()));
                terminal->network = &self;
                terminal->peer = message.peer;
                terminal->session = message.session;
            } catch (const std::exception& failure) {
                refuseSession(self, message, failure.what());
                continue;
            }
            Logger::info("Nodes", "{} opened a session here", who);
        }
        // What each CLI showed goes back; a closed session or a lost node takes its terminal away.
        for (const auto& [node, terminal] : terminals()) {
            bool closed = false;
            for (auto& [part, body] : terminal->take()) {
                closed |= part == Part::Closed;
                self.sendSession(terminal->peer, terminal->session, part, body);
            }
            const auto* peer = self.peer(terminal->peer);
            if (closed || !peer || peer->state != Nodes::Network::State::Ready) removeTerminal(node);
        }
    };
    // Peers learn at once that this node goes, its sessions too; the sockets keep a moment to send it.
    network.onRetire([terminals, removeTerminal, cli, sessions = sessions.ref()](Nodes::Network& self) {
        if (auto* target = cli.get()) target->forget(*sessions);
        for (const auto& [node, terminal] : terminals()) {
            self.sendSession(terminal->peer, terminal->session, Nodes::Network::SessionPart::Closed);
            removeTerminal(node);
        }
        self.leave();
    });
    // The node of this machine among the children: the one with the devices.
    const auto selfNode = [runtime, branch = root.id()] {
        const auto type = runtime->blueprints.id<Nodes::Node>();
        for (const auto child : runtime->registry.children(branch))
            if (auto* node = static_cast<Nodes::Node*>(runtime->factory.resolve(child, type)); node && node->self())
                return child;
        return Lattice::InvalidNodeId;
    };
    // Known nodes come once the configuration has set the directory: at the first maintain.
    network.onMaintain([known = known.ref(), apply, addRemote, others, serveSessions, selfNode, runtime,
                        branch = root.id(), loaded = std::make_shared<bool>(false),
                        nextSummary = std::make_shared<std::chrono::steady_clock::time_point>()](Nodes::Network& self) {
        if (!*loaded) {
            *loaded = true;
            std::vector<std::string> failures;
            if (auto self = known->self(failures)) apply(branch, self->document.root(), self->file.string());
            // Listening before anyone asks: other nodes reach this one as soon as it runs.
            try {
                self.start();
            } catch (const std::exception& failure) { Logger::error("Nodes", "{}", failure.what()); }
            if (!self.beaconFailure().empty()) Logger::warning("Nodes", "no beacon: {}", self.beaconFailure());
            for (const auto& node : known->read(failures)) try {
                    addRemote(node.name, node.document.root(), node.file.string());
                } catch (const std::exception& failure) {
                    failures.push_back(std::format("{}: {}", node.file.string(), failure.what()));
                }
            for (const auto& failure : failures) Logger::warning("Nodes", "{}", failure);
        }
        self.serve();
        serveSessions(self);
        // What this node is goes to those who trust it; a change reaches them within half a second.
        if (const auto now = std::chrono::steady_clock::now(); now >= *nextSummary) {
            *nextSummary = now + std::chrono::milliseconds{500};
            if (const auto node = selfNode(); node != Lattice::InvalidNodeId)
                self.setSummary(describe(*runtime, node).encode());
        }
        // A known node heard somewhere new keeps that address after a restart.
        std::vector<std::string> failures;
        for (const auto& neighbor : self.arrivals()) {
            const bool trusted =
                self.trusted(neighbor.key) && known->relocate(neighbor.key, neighbor.address, failures);
            Logger::info("Nodes", "{} nearby at {}{}", neighbor.name, neighbor.address, trusted ? "" : ", not trusted");
        }
        for (const auto& failure : failures) Logger::warning("Nodes", "{}", failure);
        // A node that asks is a child at once: `Node:<name>`, its `trust` a pending choice. At most
        // a few wait, so that the network cannot fill the tree.
        auto nodes = others();
        const auto requests = self.requests();
        // Gone, expired or answered elsewhere: nothing asks any more.
        for (const auto& [id, node] : nodes)
            if (node->asking() && std::ranges::none_of(requests, [&](const auto& r) { return r.key == node->key; }))
                runtime->builder.del(branch, id);
        std::erase_if(nodes, [&](const auto& node) { return !runtime->registry.get(node.first); });
        size_t waiting = std::ranges::count_if(nodes, [](const auto& node) { return node.second->asking(); });
        for (const auto& request : requests) {
            if (waiting >= 8) break;
            if (std::ranges::any_of(nodes, [&](const auto& node) { return node.second->key == request.key; })) continue;
            const auto [node, name] = addRemote(
                request.name,
                Lattice::Object{{"key", Lattice::Value{request.key}}, {"address", Lattice::Value{request.address}}},
                "request", "Nodes::Asking");
            ++waiting;
            Logger::warning("Nodes", "{} at {} asks to connect: {}/trust ∈ {{reject, once, trust}}", name,
                            request.address, runtime->ops.stringPath(node));
        }
        // Trust decides the file: kept for `trust`, none for `once`; `reject` removes the node.
        for (const auto& [id, node] : nodes) {
            if (!node->takeTrustChange()) continue;
            const auto name = runtime->registry.require(id).name;
            if (node->trust == "trust")
                known->write(name, Lattice::Object{{"address", Lattice::Value{node->address}},
                                                   {"key", Lattice::Value{node->key}}});
            else
                known->remove(name);
            if (node->trust == "reject") runtime->builder.del(branch, id);
        }
        // A node allowed by `allow` that connected here becomes known: its child and its file, its
        // address to connect back after a restart.
        for (const auto id : self.strangers()) {
            self.adopt(id);
            const auto& peer = *self.peer(id);
            Lattice::Object values{{"address", Lattice::Value{peer.address}}, {"key", Lattice::Value{peer.key}}};
            const auto [node, name] = addRemote(peer.handshake.name, values, "connected");
            known->write(name, std::move(values));
            Logger::info("Nodes", "{} connected: known as Node:{}", peer.address, name);
        }
    });
    // `devices`: every node and its devices — this one as it is, the others as they said.
    network.action<std::string>(
        "session",
        [cli, sessions = sessions.ref()](Nodes::Network&, Lattice::ActionContext& context, std::string node) {
            auto* target = cli.get();
            if (!target) throw std::runtime_error("no CLI here to open a session from");
            target->openSession(context, *sessions, std::move(node));
        },
        {"node"});
    network.action("devices", [runtime, selfNode, others](Nodes::Network& self, Lattice::ActionContext& context) {
        Lattice::TreeFormatter output("Nodes", Lattice::TextTheme::system());
        if (const auto node = selfNode(); node != Lattice::InvalidNodeId)
            addDevices(output.branch(std::format("{}  <a2>self</>", self.name)), describe(*runtime, node), true);
        auto rest = others();
        std::ranges::sort(rest, {},
                          [runtime](const auto& entry) { return runtime->registry.require(entry.first).name; });
        for (const auto& [id, node] : rest) {
            const auto status = node->status.read();
            auto line =
                std::format("{}  {}", runtime->registry.require(id).name, stateMark(status.state, status.detail));
            if (status.latency && status.state == Lattice::Status::State::Ready)
                line += std::format(" <mut>{} ms</>",
                                    std::chrono::duration_cast<std::chrono::milliseconds>(*status.latency).count());
            bool current = false;
            const auto summary = node->summary(current);
            if (summary && !current) line += "  <mut>devices as last seen</>";
            auto& branch = output.branch(line);
            if (summary) addDevices(branch, *summary, current);
        }
        context.emit(Lattice::Value{output.format().render()});
    });
    network.action("nearby", [](Nodes::Network& self, Lattice::ActionContext& context) {
        std::string text;
        for (const auto& neighbor : self.nearby()) {
            bool up = false;
            for (const auto& [id, peer] : self.peers())
                up |= peer.key == neighbor.key && peer.state == Nodes::Network::State::Ready;
            text += std::format("{}  {}  {}\n", neighbor.name, neighbor.address,
                                up                           ? "connected"
                                : self.trusted(neighbor.key) ? "trusted"
                                                             : "not trusted");
        }
        if (text.empty())
            text = self.beaconFailure().empty()
                       ? std::format("no node heard: UDP {} (multicast {}) may be closed by a firewall here or there",
                                     Control::Beacon::DefaultPort, Control::Beacon::DefaultGroup)
                       : "no beacon: " + self.beaconFailure();
        context.emit(Lattice::Value{text});
    });
    network.action("address", [](Nodes::Network& self, Lattice::ActionContext& context) {
        context.emit(
            Lattice::Value{std::format("{}  key {}  data {}", self.address(), self.publicKey(), self.dataAddress())});
    });
    network.action<std::string>(
        "allow", [](Nodes::Network& self, Lattice::ActionContext&, std::string key) { self.allow(key); }, {"key"});
    network.action("peers", [](Nodes::Network& self, Lattice::ActionContext& context) {
        std::string text;
        for (const auto& [id, peer] : self.peers())
            text += std::format("{} {} {} {}\n", peer.handshake.name.empty() ? "?" : peer.handshake.name,
                                peer.incoming ? "in" : "out", Nodes::Network::stateName(peer.state),
                                peer.latency ? std::format("{} µs", peer.latency->count()) : "");
        context.emit(Lattice::Value{text.empty() ? "no peers" : text});
    });
    network.action<std::string>(
        "connect",
        [known = known.ref(), addRemote, others, apply, runtime](Nodes::Network& self, Lattice::ActionContext& context,
                                                                 std::string name) {
            // Where it listens and its key, as its beacon says.
            const auto nearby = self.nearby();
            const auto found =
                std::ranges::find_if(nearby, [&](const auto& neighbor) { return neighbor.name == name; });
            if (found == nearby.end())
                throw std::runtime_error(std::format("{} is not heard nearby (nearby lists who is)", name));
            Lattice::Object values{{"address", Lattice::Value{found->address}}, {"key", Lattice::Value{found->key}}};
            // A node already here — by its key or its name — is updated, not built twice.
            const auto nodes = others();
            const auto here = std::ranges::find_if(nodes, [&](const auto& node) {
                return node.second->key == found->key || runtime->registry.require(node.first).name == name;
            });
            if (here != nodes.end()) {
                name = runtime->registry.require(here->first).name;
                apply(here->first, values, "connect");
            } else
                name = addRemote(name, values, "connect").second;
            known->write(name, std::move(values));
            context.emit(Lattice::Value{std::format("{} → {}, saved in {}", name, found->address, known->directory)});
        },
        {"name"});
    network.action<std::string>("forget",
                                [known = known.ref(), runtime = network.ref().runtime(), branch = root.id()](
                                    Nodes::Network&, Lattice::ActionContext& context, std::string name) {
                                    const auto node =
                                        runtime->registry.find(name, branch, runtime->blueprints.id<Nodes::Node>());
                                    if (node != Lattice::InvalidNodeId) runtime->builder.del(branch, node);
                                    known->remove(name);
                                    context.emit(Lattice::Value{std::format("{} forgotten", name)});
                                },
                                {"name"});

    // This machine is a node like the others, under its own name.
    root.compose("Nodes::Self", name);
}
