#include <algorithm>
#include <chrono>
#include <format>
#include <memory>

#include <Lattice/Composition.hpp>
#include <cli/Command.hpp>
#include <lattice-logger/Logger.hpp>
#include <machine/CpuDevice.hpp>
#include <machine/Node.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <nodes/KnownNodes.hpp>
#include <nodes/Network.hpp>
#include <nodes/Node.hpp>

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

// A device goes after its consumers: it closes the transport into its memory and serves
// it until drained — maintain no longer serves a retiring node.
template<class Device>
void closeOnRetire(Lattice::ObjectBuild<Device>& device) {
    device.onRetire([](Device& self) { self.memory().close(); });
    device.readyToDestroy([self = device.ref()](const Device&) {
        self->memory().progress();
        return self->memory().drain().status() != Async::Completion::Status::Pending;
    });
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
}

// This machine: the node and its devices. Consumers mount a device by its type (CpuDevice,
// GpuDevice) for local access.
auto composeSelf(NodeBuild& slot) {
    auto node = slot.construct<Nodes::Node>(slot.mount<Nodes::Network>().ref(), std::make_unique<Machine::Node>());
    exportNode(node);
    auto& machine = *node->machine();

    // One CPU device per NUMA node; the first is the host's. Its threads poll 50 µs for the
    // next job before they sleep: the jobs of one step follow each other that closely
    auto numa = machine.info().memory.nodes;
    if (numa.empty()) numa.emplace_back();
    uint64_t domain = 1;
    for (size_t i = 0; i < numa.size(); ++i) {
        auto cpu = slot.emplaceShared<Machine::CpuDevice>(
            std::format("cpu{}", i), numa[i], Transfer::DomainId{domain++}, machine.events(), i == 0,
            std::chrono::microseconds{50}, coresOf(machine.info(), numa[i]));
        cpu.action("pool", [](Machine::CpuDevice& self, Lattice::ActionContext& context) {
            context.emit(Lattice::Value{std::format("{} threads, {} cores, spin {} µs", self.pool().threads(),
                                                    self.pool().cores(), self.pool().spin().count())});
        });
        cpu.status(cpu->status);
        closeOnRetire(cpu);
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
    closeOnRetire(gpu);
    return node;
}

// Another node: `connect` and its file build it, setting its address and key.
auto composeRemote(NodeBuild& slot) {
    auto node = slot.construct<Nodes::Node>(slot.mount<Nodes::Network>().ref());
    node.param("address", node->address);
    node.param("key", node->key);
    exportNode(node);
    return node;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Nodes::Node, composeSelf>("Self"),
    Lattice::implementation<Nodes::Node, composeRemote>("Remote"),
};

}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Nodes",
    .version = {1, 0, 0},
    .dependencies = {{.id = "StdIo", .min = {1, 0, 0}}},
    .implementations = implementations,
};

// The network of nodes: this machine and the others, each a Node with its devices.
extern "C" void compose(NodeBuild root) {
    // The network of nodes: a peer's command line runs here as if typed in this CLI.
    auto exports = root.exports();
    auto tree = root.tree();
    auto commands = std::make_shared<Console::CommandDispatcher>();
    commands->setExports(exports);
    commands->setTree(tree);
    const auto top = tree.root(root.id());
    // One node per machine: its data in `user/nodes`, its name from there or the machine's.
    auto known = root.emplace<Nodes::KnownNodes>("known", root.mount<IOSubsystem>().ref());
    auto* runtime = known.ref().runtime();
    std::vector<std::string> failures;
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
    // Peers learn at once that this node goes; the sockets keep a moment to send it.
    network.onRetire([](Nodes::Network& self) { self.leave(); });
    network.param("listen", network->listen);
    network.param("encrypt", network->encrypt);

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
    // A remote node is a child built from the implementation.
    const auto addRemote = [runtime, branch = root.id(), apply](const std::string& name, const Lattice::Object& values,
                                                                std::string_view origin) {
        apply(runtime->builder.add(branch, runtime->blueprints.resolve("Nodes::Remote"), name), values, origin);
    };
    // Known nodes come once the configuration has set the directory: at the first maintain.
    network.onMaintain([known = known.ref(), apply, addRemote, runtime, branch = root.id(),
                        loaded = std::make_shared<bool>(false)](Nodes::Network& self) {
        if (!*loaded) {
            *loaded = true;
            std::vector<std::string> failures;
            if (auto self = known->self(failures)) apply(branch, self->document.root(), self->file.string());
            for (const auto& node : known->read(failures)) try {
                    addRemote(node.name, node.document.root(), node.file.string());
                } catch (const std::exception& failure) {
                    failures.push_back(std::format("{}: {}", node.file.string(), failure.what()));
                }
            for (const auto& failure : failures) Logger::warning("Nodes", "{}", failure);
        }
        self.serve();
        // A trusted node that connected here becomes known: its child and its file, its address
        // to connect back after a restart.
        for (const auto id : self.strangers()) {
            self.adopt(id);
            const auto& peer = *self.peer(id);
            auto name = peer.handshake.name.empty() ? std::string{"node"} : peer.handshake.name;
            for (size_t n = 2;
                 runtime->registry.find(name, branch, runtime->blueprints.id<Nodes::Node>()) != Lattice::InvalidNodeId;
                 ++n)
                name = std::format("{}-{}", peer.handshake.name, n);
            Lattice::Object values{{"address", Lattice::Value{peer.address}}, {"key", Lattice::Value{peer.key}}};
            addRemote(name, values, "connected");
            known->write(name, std::move(values));
            Logger::info("Nodes", "{} connected: known as Node:{}", peer.address, name);
        }
    });
    network.action("address", [](Nodes::Network& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{std::format("{}  key {}", self.address(), self.publicKey())});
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
    network.action<std::string, std::string, std::string>(
        "connect",
        [known = known.ref(), addRemote](Nodes::Network&, Lattice::ActionContext& context, std::string name,
                                         std::string address, std::string key) {
            Lattice::Object values{{"address", Lattice::Value{address}}, {"key", Lattice::Value{key}}};
            addRemote(name, values, "connect");
            known->write(name, std::move(values));
            context.emit(Lattice::Value{std::format("{} → {}, saved in {}", name, address, known->directory)});
        },
        {"name", "address", "key"});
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
