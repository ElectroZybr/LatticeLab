#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <map>
#include <set>
#include <memory>

#include <Lattice/Composition.hpp>
#include <Lattice/Lattice.hpp>
#include <cli/CLI.hpp>
#include <bench/EdgeBench.hpp>
#include <cli/Command.hpp>
#include <lattice-logger/Logger.hpp>
#include <lattice-tools/TableFormatter.hpp>
#include <lattice-tools/TreeFormatter.hpp>
#include <machine/CpuDevice.hpp>
#include <machine/Node.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <nodes/Carry.hpp>
#include <nodes/KnownNodes.hpp>
#include <nodes/Links.hpp>
#include <nodes/Network.hpp>
#include <nodes/Piece.hpp>
#include <nodes/Router.hpp>
#include <nodes/Node.hpp>
#include <nodes/Session.hpp>
#include <nodes/Sessions.hpp>
#include <nodes/Summary.hpp>
#include <nodes/TopologyTables.hpp>
#include <nodes/Transports.hpp>
#include <nodes/VirtualTopology.hpp>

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

// A node as `status` shows it.
std::string text(const Nodes::Node::Description& node) {
    using Absent = Nodes::Node::Description::Absent;
    if (node.self) return std::format("self {} {}, key {}", node.name, node.address, node.key);
    if (node.absent) {
        switch (*node.absent) {
        case Absent::Failed: return node.detail;
        case Absent::NoKey: return "no key";
        case Absent::Waiting: return "waiting for it to connect";
        case Absent::NotConnected: return "not connected";
        }
    }
    auto line = std::format("{} {}", Nodes::Network::stateName(*node.state),
                            node.incoming ? "(it connected here)" : node.address);
    if (*node.state == Nodes::Network::State::Ready)
        line += std::format(", {} (instance {:x})", node.name, node.instance);
    if (node.latency) line += std::format(", round trip {} µs", node.latency->count());
    if (!node.detail.empty()) line += ": " + node.detail;
    return line;
}

std::string text(const Nodes::Node::DataBench& bench) {
    return std::format("{} bytes, {} rounds: round trip {:.1f} us, {:.2f} GB/s each way", bench.size, bench.rounds,
                       bench.roundTrip.count() * 1e6, bench.bandwidth / 1e9);
}

// What every node shows, this one or another: its status, a message to its log, a command line run there.
void exportNode(Lattice::ObjectBuild<Nodes::Node>& node) {
    node.onMaintain([](Nodes::Node& self) { self.serve(); });
    node.status(node->status);
    node.action("status", [](Nodes::Node& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{text(self.describe())});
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
                                 context.emit(Lattice::Value{text(self.databench(bytesOf(size)))});
                             },
                             {"size"});
}

// What this node says about itself: its devices as they are now.
// The devices of this node as domains of its topology.
std::vector<Nodes::Router::Device> devicesOf(Lattice::NodeSystem& runtime, Lattice::NodeId self) {
    std::vector<Nodes::Router::Device> devices;
    const auto cpuType = runtime.blueprints.find<Machine::CpuDevice>();
    const auto gpuType = runtime.blueprints.find<Machine::GpuDevice>();
    auto* node = static_cast<Nodes::Node*>(runtime.factory.resolve(self, runtime.blueprints.id<Nodes::Node>()));
    for (const auto child : runtime.registry.children(self)) {
        const auto& name = runtime.registry.require(child).name;
        if (auto* cpu = cpuType == Lattice::InvalidBlueprintId
                            ? nullptr
                            : static_cast<Machine::CpuDevice*>(runtime.factory.resolve(child, cpuType)))
            devices.push_back({name, Nodes::Router::Device::Kind::Cpu, {}, uint32_t(cpu->pool().threads())});
        else if (gpuType != Lattice::InvalidBlueprintId) {
            auto* gpu = static_cast<Machine::GpuDevice*>(runtime.factory.resolve(child, gpuType));
            if (!gpu) continue;
            Nodes::Router::Device device{name, Nodes::Router::Device::Kind::Gpu, {}};
            // The adapter's PCI ids find what the system says of its link.
            for (const auto& known : node->machine()->info().gpus)
                if (known.pcie && known.vendorId == gpu->adapterInfo().vendor &&
                    known.deviceId == gpu->adapterInfo().device)
                    device.link = Nodes::linkOf(*known.pcie);
            devices.push_back(std::move(device));
        }
    }
    return devices;
}

// `Bench` runs the edge benches on the host and the first GPU of this node.
void setEdgeBenchTarget(Lattice::NodeSystem& runtime, Lattice::NodeId self) {
    const auto cpuType = runtime.blueprints.find<Machine::CpuDevice>();
    const auto gpuType = runtime.blueprints.find<Machine::GpuDevice>();
    Nodes::EdgeBench::Target target;
    for (const auto child : runtime.registry.children(self)) {
        if (cpuType != Lattice::InvalidBlueprintId)
            if (auto* cpu = static_cast<Machine::CpuDevice*>(runtime.factory.resolve(child, cpuType));
                cpu && cpu->host())
                target.host = &cpu->memory();
        if (gpuType != Lattice::InvalidBlueprintId && !target.gpu)
            if (auto* gpu = static_cast<Machine::GpuDevice*>(runtime.factory.resolve(child, gpuType)))
                target.gpu = &gpu->memory();
    }
    Nodes::EdgeBench::setTarget(target.host && target.gpu ? std::optional{target} : std::nullopt);
}

std::string rate(double bytesPerSecond) { return std::format("{:.2f} GB/s", bytesPerSecond / 1e9); }

std::string span(Topology::Seconds time) {
    const auto seconds = time.count();
    if (seconds < 1e-3) return std::format("{:.0f} us", seconds * 1e6);
    if (seconds < 1) return std::format("{:.1f} ms", seconds * 1e3);
    return std::format("{:.2f} s", seconds);
}

constexpr const char* ContradictedIndependent = "⇏";
constexpr const char* ContradictedDependent = "↮";

// One value when the two ways agree within the jitter, else both; a dash when nobody measured.
std::string ways(std::optional<double> there, std::optional<double> back, auto show) {
    if (!there && !back) return "—";
    if (!there || !back) return show(there ? *there : *back);
    if (std::abs(*there - *back) <= 0.2 * std::max(*there, *back)) return show(*there);
    return show(*there) + " / " + show(*back);
}

// Latency is half a round trip: one value for both ways.
std::string latency(std::optional<double> there, std::optional<double> back) {
    if (!there && !back) return "—";
    return span(Topology::Seconds{there && back ? (*there + *back) / 2 : there ? *there : *back});
}

std::optional<double> seconds(std::optional<Topology::Seconds> time) {
    return time.transform([](Topology::Seconds value) { return value.count(); });
}

// The graph as `topology` shows it: a table of links, then the nodes and the age of their pieces.
std::string text(const Topology::Graph& graph, const Nodes::Network& network) {
    const auto links = Nodes::linksOf(graph);
    const bool broken = std::ranges::any_of(
        links, [](const Nodes::Link& link) { return !link.there.usable || (link.back && !link.back->usable); });
    Lattice::BasicTable table;
    for (const auto* column : {"link", "transport", "spec bw", "spec lat", "bench bw", "bench lat"})
        table.addColumn<std::string>(column);
    if (broken) table.addColumn<std::string>("state");
    for (const auto& link : links) {
        const auto& there = link.there;
        const auto& back = link.back;
        // A measure that contradicts the graph shows what it found, marked for the colour below.
        const auto shown = link.observed.value_or(link.duplex);
        const bool contradicted = link.observed && *link.observed != link.duplex;
        const auto arrow = shown == Nodes::Duplex::OneWay        ? "→"
                           : shown == Nodes::Duplex::Independent ? (contradicted ? ContradictedIndependent : "⇄")
                                                                 : (contradicted ? ContradictedDependent : "↔");
        auto name =
            std::format("{}.{} {} {}.{}", link.from.node, link.from.device, arrow, link.to.node, link.to.device);
        auto transport = there.transport;
        if (back && back->transport != there.transport) transport += " / " + back->transport;
        auto specRate = ways(there.bandwidth, back ? std::optional{back->bandwidth} : std::nullopt, rate);
        auto specLatency = latency(there.latency.count(), back ? std::optional{back->latency.count()} : std::nullopt);
        auto benchRate = ways(there.measured.bandwidth, back ? back->measured.bandwidth : std::nullopt, rate);
        auto benchLatency =
            latency(seconds(there.measured.latency), back ? seconds(back->measured.latency) : std::nullopt);
        if (broken)
            table.addRow(std::move(name), std::move(transport), std::move(specRate), std::move(specLatency),
                         std::move(benchRate), std::move(benchLatency),
                         std::string{there.usable && (!back || back->usable) ? "" : "unusable"});
        else
            table.addRow(std::move(name), std::move(transport), std::move(specRate), std::move(specLatency),
                         std::move(benchRate), std::move(benchLatency));
    }

    Lattice::TableFormatter formatter;
    Lattice::TableFormatter::Desc description;
    description.maxRows = Lattice::TableFormatter::Desc::Unlimited;
    description.maxColumnWidth = Lattice::TableFormatter::Desc::Unlimited;
    auto output = Lattice::TextFormatter::format("<a2>{}</>", "topology");
    for (const auto line : formatter.view(table, description)) {
        output.append("\n");
        output.append(line);
    }

    output.append("\n");
    output.append(Lattice::TextFormatter::format("<a2>{}</>", "executors"));
    for (const auto domain : graph.domains()) {
        std::string line;
        for (const auto id : graph.executors(domain)) {
            const auto& executor = graph.executorAt(id);
            line += line.empty() ? "" : ", ";
            line += executor.name + (executor.slots > 1 ? std::format(" ×{}", executor.slots) : "") +
                    (executor.cpu ? " (cpu)" : "");
        }
        if (line.empty()) continue;
        const auto& name = graph.name(domain);
        output.append("\n");
        output.append(Lattice::TextFormatter::format("{}.{}  <mut>{}</>", name.node, name.device, line));
    }

    std::set<std::string> others;
    for (const auto domain : graph.domains())
        if (graph.name(domain).node != graph.self()) others.insert(graph.name(domain).node);
    output.append("\n");
    output.append(Lattice::TextFormatter::format("{}  <a2>self</>", graph.self()));
    const auto now = std::chrono::steady_clock::now();
    for (const auto& node : others) {
        output.append("\n");
        const auto piece = network.knownPieces().find(node);
        if (piece == network.knownPieces().end()) {
            output.append(Lattice::TextFormatter::format("{}  <mut>not told</>", node));
            continue;
        }
        output.append(Lattice::TextFormatter::format(
            "{}  <mut>version {}, {} s ago</>", node, piece->second.version,
            std::chrono::duration_cast<std::chrono::seconds>(now - piece->second.received).count()));
    }
    auto rendered = output.render();
    // A table cell has one style: the arrows are marked by other glyphs of the same width and painted here.
    for (const auto& [mark, arrow] : {std::pair{std::string_view{ContradictedIndependent}, "⇄"},
                                      std::pair{std::string_view{ContradictedDependent}, "↔"}})
        for (auto at = rendered.find(mark); at != std::string::npos; at = rendered.find(mark, at))
            rendered.replace(at, mark.size(), Lattice::TextFormatter::format("<err>{}</>", arrow).render());
    return rendered;
}

// Who works at the ends of an edge: `copy → compute`.
std::string workers(const Topology::Graph& graph, const Topology::Edge& edge) {
    const auto names = [&](const std::vector<Topology::ExecutorId>& executors) {
        std::string out;
        for (const auto id : executors) out += (out.empty() ? "" : "+") + graph.executorAt(id).name;
        return out.empty() ? std::string{"—"} : out;
    };
    return names(edge.cost.send) + " → " + names(edge.cost.recv);
}

std::string text(const Topology::Graph& graph, const Topology::Route& route) {
    if (!route.found) return "no route";
    if (route.hops.empty()) return "already there";
    auto out = route.hops.front().from.node + "." + route.hops.front().from.device;
    for (const auto& hop : route.hops) out += " → " + hop.to.node + "." + hop.to.device;
    out += std::format("   {}\n", span(route.time));
    for (const auto& hop : route.hops)
        out +=
            std::format("  {}.{} → {}.{}  {}  {}\n", hop.from.node, hop.from.device, hop.to.node, hop.to.device,
                        span(hop.time), hop.edge ? workers(graph, graph.edgeAt(*hop.edge)) : "(its owner's segment)");
    return out;
}

// `desk.gpu0` → a domain of the graph.
Topology::DomainId domainOf(const Topology::Graph& graph, std::string_view text) {
    const auto dot = text.find('.');
    if (dot == std::string_view::npos) throw std::runtime_error(std::format("'{}' is not node.device", text));
    const auto found = graph.find({std::string{text.substr(0, dot)}, std::string{text.substr(dot + 1)}});
    if (!found) throw std::runtime_error(std::format("no domain {}", text));
    return *found;
}

// A real transfer next to what the graph expected of it, leg by leg.
struct CarryReport {
    struct Leg {
        std::string name;
        Topology::Seconds expected{};
        Topology::Seconds actual{};
    };
    std::string from, to, size;
    bool found = false;
    std::vector<Leg> legs;
    Leg total;
};

std::string text(const CarryReport& report) {
    auto out = std::format("{} → {}  {}\n{:<16}{:>12}{:>12}{:>9}\n", report.from, report.to, report.size, "", "route",
                           "carry", "ratio");
    const auto line = [&](const CarryReport::Leg& leg) {
        const bool known = report.found && leg.expected.count() > 0;
        out += std::format("{:<16}{:>12}{:>12}{:>9}\n", leg.name, known ? span(leg.expected) : "—", span(leg.actual),
                           known ? std::format("×{:.2f}", leg.actual / leg.expected) : "—");
    };
    for (const auto& leg : report.legs)
        if (leg.expected.count() > 0 || leg.actual.count() > 0) line(leg);
    line(report.total);
    return out;
}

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
    .name = "Nodes",
    .description = "Machine resources (NUMA CPU, GPU, memory domains) and multi-node cluster networking",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "StdIo", .min = {1, 0, 0}}},
    .implementations = implementations,
};

// The network of nodes: this machine and the others, each a Node with its devices.
namespace {
// Path segment sequence matching Wgui `client.js:#pathOf` (`"/Type:name/..."`).
std::string wguiPathOf(const Lattice::TreeView& tree, Lattice::NodeId rootNode, Lattice::NodeId id) {
    std::vector<std::string> parts;
    for (Lattice::NodeId cur = id; cur != Lattice::InvalidNodeId && cur != rootNode;) {
        const auto info = tree.info(cur);
        std::string segment = info.type;
        if (!info.type.empty() && !info.name.empty())
            segment += ":" + info.name;
        else if (segment.empty())
            segment = info.name;
        parts.push_back(std::move(segment));
        cur = info.parent;
    }
    if (parts.empty()) return "/";
    std::string path;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) path += "/" + *it;
    return path;
}

std::string statusLabel(const Lattice::Status::Snapshot& snapshot) {
    if (snapshot.state == Lattice::Status::State::Ready)
        return snapshot.detail.empty() ? std::string{"up"} : snapshot.detail;
    return std::string{Lattice::Status::name(snapshot.state)};
}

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
    auto io = root.mount<IOSubsystem>().ref();
    auto known = instance.empty() ? root.emplace<Nodes::KnownNodes>("known", *io)
                                  : root.emplace<Nodes::KnownNodes>(
                                        "known", *io, std::format("user/nodes/{}", instance), "tcp://*:*", instance);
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
    // This node's topology: its piece from its devices, the pieces other nodes tell, plus read-only tables.
    auto topologyBranch = root.branch("topology");
    auto topology = topologyBranch.construct<Nodes::Router, Topology::TopologyAPI>(name);
    auto linksTable = topologyBranch.emplace<Nodes::TopologyTable>("links");
    Lattice::exportTable(linksTable);
    auto domainsTable = topologyBranch.emplace<Nodes::TopologyTable>("domains");
    Lattice::exportTable(domainsTable);
    // What `measure` found to each node, one way: outlives the edge when the node goes for a moment.
    const auto sent = std::make_shared<std::map<std::string, Topology::Measured>>();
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
    struct VirtualState {
        std::string path;
        uint64_t version = 1;
        std::vector<std::string> nodes;
        std::vector<Nodes::DomainMeta> meta;
        std::unordered_map<Topology::ResourceId, std::string> resources;
    };
    const auto virtualState = std::make_shared<VirtualState>();

    const auto syncTopologyTables = [runtime, tree, top, selfNode, others, router = topology.ref(),
                                     links = linksTable.ref(), domains = domainsTable.ref(), virtualState, name]() {
        std::vector<Nodes::DomainMeta> meta;
        if (const auto selfId = selfNode(); selfId != Lattice::InvalidNodeId) {
            const auto cpuType = runtime->blueprints.find<Machine::CpuDevice>();
            const auto gpuType = runtime->blueprints.find<Machine::GpuDevice>();
            for (const auto child : runtime->registry.children(selfId)) {
                const auto& devName = runtime->registry.require(child).name;
                if (cpuType != Lattice::InvalidBlueprintId) {
                    if (auto* cpu = static_cast<Machine::CpuDevice*>(runtime->factory.resolve(child, cpuType))) {
                        meta.push_back({name,
                                        devName,
                                        "cpu",
                                        {},
                                        statusLabel(cpu->status.read()),
                                        wguiPathOf(tree, top, child),
                                        false});
                        continue;
                    }
                }
                if (gpuType != Lattice::InvalidBlueprintId) {
                    if (auto* gpu = static_cast<Machine::GpuDevice*>(runtime->factory.resolve(child, gpuType))) {
                        meta.push_back({name,
                                        devName,
                                        "gpu",
                                        {},
                                        statusLabel(gpu->status.read()),
                                        wguiPathOf(tree, top, child),
                                        false});
                    }
                }
            }
        }
        for (const auto& [id, node] : others()) {
            const auto desc = node->describe();
            const auto peerName = !desc.name.empty() ? desc.name : runtime->registry.require(id).name;
            meta.push_back({peerName, {}, {}, {}, statusLabel(node->status.read()), wguiPathOf(tree, top, id), false});
        }
        meta.insert(meta.end(), virtualState->meta.begin(), virtualState->meta.end());
        Nodes::syncLinksTable(*links, router->graph(), virtualState->resources);
        Nodes::syncDomainsTable(*domains, router->graph(), meta);
    };
    topology.param("virtual", virtualState->path)
        .setter([virtualState, router = topology.ref(), io,
                 syncTopologyTables](const std::string& nextPath) -> Lattice::ParamResult {
            if (nextPath.empty()) {
                for (const auto& node : virtualState->nodes)
                    if (node != router->node()) router->graph().forget(node);
                virtualState->nodes.clear();
                virtualState->meta.clear();
                virtualState->resources.clear();
                virtualState->path.clear();
                syncTopologyTables();
                return {};
            }
            try {
                const auto doc = io->read(std::filesystem::path{nextPath});
                auto parsed = Nodes::parseVirtualTopology(doc.root(), router->node(), ++virtualState->version);
                auto resourceMap = Nodes::applyVirtualTopology(router->graph(), virtualState->nodes, parsed);
                virtualState->nodes = std::move(parsed.nodes);
                virtualState->meta = std::move(parsed.meta);
                virtualState->resources = std::move(resourceMap);
                virtualState->path = nextPath;
                syncTopologyTables();
                return {};
            } catch (const std::exception& failure) {
                return Lattice::reject(Lattice::ParamError::Invalid, failure.what());
            }
        });
    network->onState = [router = topology.ref(), network = network.get(),
                        syncTopologyTables](const Nodes::Network::Peer& peer, Nodes::Network::State state) {
        const auto who = peer.handshake.name.empty() ? peer.address : peer.handshake.name;
        // A node no longer ready leaves the topology here; it tells its piece again when it comes back.
        if (state != Nodes::Network::State::Ready && !peer.handshake.name.empty() &&
            peer.handshake.name != network->name) {
            router->graph().forget(peer.handshake.name);
            network->dropPiece(peer.handshake.name);
            syncTopologyTables();
        }
        if (state == Nodes::Network::State::Refused)
            Logger::warning("Nodes", "{} refused: {}", who, peer.refusal);
        else
            Logger::info("Nodes", "{} {}", who, Nodes::Network::stateName(state));
    };
    // Known nodes come once the configuration has set the directory: at the first maintain.
    network.onMaintain([known = known.ref(), apply, addRemote, others, serveSessions, selfNode, runtime, sent,
                        syncTopologyTables, router = topology.ref(), branch = root.id(),
                        loaded = std::make_shared<bool>(false),
                        nextSummary = std::make_shared<std::chrono::steady_clock::time_point>(),
                        nextCards = std::make_shared<std::chrono::steady_clock::time_point>(),
                        networks = std::make_shared<std::vector<Lattice::SystemInfo::NetworkInfo>>(),
                        cards = std::make_shared<std::map<std::string, std::optional<Nodes::Router::Card>>>()](
                           Nodes::Network& self) {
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
        bool graphUpdated = false;
        for (const auto& piece : self.pieces()) try {
                graphUpdated |= router->graph().apply(Nodes::PieceWire::decode(piece.bytes));
            } catch (const std::exception& failure) {
                Logger::warning("Nodes", "the topology of {}: {}", piece.node, failure.what());
            }
        // What this node is goes to those who trust it; a change reaches them within half a second.
        if (const auto now = std::chrono::steady_clock::now(); now >= *nextSummary) {
            *nextSummary = now + std::chrono::milliseconds{500};
            if (const auto node = selfNode(); node != Lattice::InvalidNodeId) {
                self.setSummary(describe(*runtime, node).encode());
                router->setDevices(devicesOf(*runtime, node));
                setEdgeBenchTarget(*runtime, node);
            }
            // Interfaces come and go while the program runs: the cards are looked up anew now and then.
            if (now >= *nextCards) {
                *nextCards = now + std::chrono::seconds{10};
                *networks = Lattice::SystemInfo::collectNetworks();
                cards->clear();
            }
            // Measured edges to the ready nodes: the last `measure`; until it, half the round trip of a ping,
            // which waits for the maintain of both nodes.
            std::map<std::string, Nodes::Router::Peer> peers;
            for (const auto& [id, peer] : self.peers()) {
                if (peer.state != Nodes::Network::State::Ready || peer.handshake.name.empty()) continue;
                auto& entry = peers.try_emplace(peer.handshake.name, peer.handshake.name).first->second;
                const auto host = Nodes::hostOf(peer.address);
                auto card = cards->find(host);
                if (card == cards->end()) {
                    const auto local = Lattice::SystemInfo::localAddressTo(host);
                    card = cards->emplace(host, local ? Nodes::cardFor(*networks, *local, host) : std::nullopt).first;
                }
                if (!entry.card) entry.card = card->second;
                if (peer.latency) {
                    const auto latency = Topology::Seconds{*peer.latency} / 2;
                    entry.latency = entry.latency ? std::min(*entry.latency, latency) : latency;
                }
                if (const auto bench = sent->find(peer.handshake.name); bench != sent->end()) {
                    entry.bandwidth = bench->second.bandwidth;
                    if (bench->second.latency) entry.latency = bench->second.latency;
                }
            }
            std::vector<Nodes::Router::Peer> ready;
            for (auto& [_, peer] : peers) ready.push_back(peer);
            router->setPeers(ready);
            const auto piece = router->graph().summary();
            self.setPiece(piece.version, Nodes::PieceWire::encode(piece));
            graphUpdated = true;
        }
        if (graphUpdated) syncTopologyTables();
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
    topology.action("topology", [network = network.get()](Nodes::Router& self, Lattice::ActionContext& context) {
        context.emit(Lattice::Value{text(self.graph(), *network)});
    });
    // The edges to other nodes, to each GPU, or to one of them, by the benches: they block for seconds, as databench.
    // An edge is measured by the node it leaves: the way back is the `measure` of that node.
    topology.action<std::optional<std::string>>(
        "measure",
        [runtime, selfNode, sent, syncTopologyTables, network = network.get()](
            Nodes::Router& self, Lattice::ActionContext& context, std::optional<std::string> device) {
            std::string nodesReport;
            std::map<std::string, Control::PeerId> ready;
            for (const auto& [id, peer] : network->peers())
                if (peer.state == Nodes::Network::State::Ready && !peer.handshake.name.empty())
                    ready.try_emplace(peer.handshake.name, id);
            const bool toNode = device && ready.contains(*device);
            for (const auto& [name, id] : ready) {
                if (device && *device != name) continue;
                const auto found = Nodes::EdgeBench::measure(Nodes::EdgeBench::NetTarget{network, id});
                (*sent)[name] = found;
                for (const auto edgeId : self.graph().edges()) {
                    const auto& edge = self.graph().edgeAt(edgeId);
                    if (self.graph().name(edge.from).node == self.node() && self.graph().name(edge.to).node == name)
                        self.graph().setMeasured(edgeId, found);
                }
                nodesReport +=
                    std::format("{}  send {}  {}\n", name, found.bandwidth ? rate(*found.bandwidth) : std::string{"—"},
                                found.latency ? span(*found.latency) : std::string{"—"});
            }
            if (toNode) {
                syncTopologyTables();
                return context.emit(Lattice::Value{nodesReport});
            }
            const auto node = selfNode();
            if (node == Lattice::InvalidNodeId) throw std::runtime_error("this node has no devices yet");
            const auto cpuType = runtime->blueprints.find<Machine::CpuDevice>();
            const auto gpuType = runtime->blueprints.find<Machine::GpuDevice>();
            Transfer::DomainAPI* host = nullptr;
            for (const auto child : runtime->registry.children(node))
                if (cpuType != Lattice::InvalidBlueprintId)
                    if (auto* cpu = static_cast<Machine::CpuDevice*>(runtime->factory.resolve(child, cpuType));
                        cpu && cpu->host())
                        host = &cpu->memory();
            if (!host || gpuType == Lattice::InvalidBlueprintId) {
                if (nodesReport.empty()) throw std::runtime_error("no host and GPU to measure");
                syncTopologyTables();
                return context.emit(Lattice::Value{nodesReport});
            }
            std::string report = nodesReport;
            for (const auto child : runtime->registry.children(node)) {
                auto* gpu = static_cast<Machine::GpuDevice*>(runtime->factory.resolve(child, gpuType));
                if (!gpu) continue;
                const auto& name = runtime->registry.require(child).name;
                if (device && *device != name && *device != self.node() + "." + name) continue;
                const auto result = Nodes::EdgeBench::measure({host, &gpu->memory()});
                auto up = result.upload;
                auto down = result.download;
                up.independence = down.independence = result.independence;
                self.setMeasured(name, up, down);
                const auto maybe = [](std::optional<double> value) { return value ? rate(*value) : std::string{"—"}; };
                const auto show = [&](const Topology::Measured& way, const Nodes::EdgeBench::Stages& stages) {
                    return std::format("{}  {}  (memory {}, bus {})", maybe(way.bandwidth),
                                       way.latency ? span(*way.latency) : "—", maybe(stages.memory), maybe(stages.bus));
                };
                report += std::format("{}  up   {}\n      down {}\n", name, show(result.upload, result.uploadStages),
                                      show(result.download, result.downloadStages));
                if (result.independence)
                    report += std::format("      both ways at once: {:.2f}  (1 independent, 0 one after another)\n",
                                          *result.independence);
            }
            syncTopologyTables();
            if (report.empty())
                throw std::runtime_error(device ? std::format("no GPU '{}'", *device) : "no GPU to measure");
            context.emit(Lattice::Value{report});
        },
        {"device"});
    const auto domainOfDevice = [runtime, selfNode](std::string_view name) -> std::optional<Transfer::DomainAPI*> {
        const auto node = selfNode();
        if (node == Lattice::InvalidNodeId) return std::nullopt;
        const auto cpuType = runtime->blueprints.find<Machine::CpuDevice>();
        const auto gpuType = runtime->blueprints.find<Machine::GpuDevice>();
        for (const auto child : runtime->registry.children(node)) {
            if (runtime->registry.require(child).name != name) continue;
            if (cpuType != Lattice::InvalidBlueprintId)
                if (auto* cpu = static_cast<Machine::CpuDevice*>(runtime->factory.resolve(child, cpuType)))
                    return cpu->host() ? nullptr : static_cast<Transfer::DomainAPI*>(&cpu->memory());
            if (gpuType != Lattice::InvalidBlueprintId)
                if (auto* gpu = static_cast<Machine::GpuDevice*>(runtime->factory.resolve(child, gpuType)))
                    return static_cast<Transfer::DomainAPI*>(&gpu->memory());
        }
        return std::nullopt;
    };
    network->findDevice = domainOfDevice;
    // A generated dataset from a device here to a device of another node, by a Route on each side.
    topology.action<std::string, std::string, std::string>(
        "carry",
        [network = network.get(), domainOfDevice](Nodes::Router& self, Lattice::ActionContext& context,
                                                  std::string from, std::string to, std::string size) {
            const auto start = from.starts_with(self.node() + ".") ? from.substr(self.node().size() + 1) : from;
            const auto device = domainOfDevice(start);
            if (!device) throw std::runtime_error(std::format("no device '{}' here", from));
            const auto dot = to.find('.');
            if (dot == std::string::npos) throw std::runtime_error(std::format("'{}' is not node.device", to));
            const auto node = to.substr(0, dot);
            std::optional<Control::PeerId> id;
            for (const auto& [peerId, peer] : network->peers())
                if (peer.state == Nodes::Network::State::Ready && peer.handshake.name == node) id = peerId;
            if (!id) throw std::runtime_error(std::format("node '{}' is not ready", node));
            const auto wait = [&](const auto& ended, auto&& serve) {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{30};
                while (!ended()) {
                    network->serve();
                    serve();
                    if (std::chrono::steady_clock::now() > deadline) throw std::runtime_error("carry: timed out");
                }
            };
            const auto pending = [](const auto& result) {
                return result.status() != Async::Completion::Status::Pending;
            };
            auto connected = network->data(*id);
            wait([&] { return pending(connected); }, [] {});
            connected.get();
            const auto channel = network->nextChannel();
            auto listening = network->pull(*id, channel, to.substr(dot + 1));
            wait([&] { return pending(listening); }, [] {});
            listening.get();
            struct Stop {
                Nodes::Network* network;
                Control::PeerId id;
                uint32_t channel;
                ~Stop() { network->stopPull(id, channel); }
            } stop{network, *id, channel};
            const auto bytes = bytesOf(size);
            Nodes::Carry carry{network->dataPeer(*id), channel, bytes, *device};
            std::vector<Nodes::Carry::Legs> rounds;
            for (int round = 0; round < 5; ++round) {
                carry.send([round](std::size_t index) { return std::byte(index * 31 + round); });
                wait([&] { return carry.arrived(); }, [&] { carry.serve(); });
                rounds.push_back(carry.finish());
            }
            const auto median = [&](double Nodes::Carry::Legs::* leg) {
                std::vector<double> times;
                for (const auto& round : rounds) times.push_back(round.*leg);
                std::ranges::sort(times);
                return Topology::Seconds{times[times.size() / 2]};
            };
            // What the graph expects of the same way, leg by leg.
            const auto& graph = self.graph();
            const auto route = graph.route(domainOf(graph, self.node() + "." + start), domainOf(graph, to), bytes);
            CarryReport report{.from = from, .to = to, .size = size, .found = route.found};
            std::array<Topology::Seconds, 3> expected{};
            for (const auto& hop : route.hops)
                expected[hop.from.node != hop.to.node ? 1 : hop.from.node == self.node() ? 0 : 2] += hop.time;
            report.legs = {{"device → host", expected[0], median(&Nodes::Carry::Legs::down)},
                           {"network", expected[1], median(&Nodes::Carry::Legs::network)},
                           {"host → device", expected[2], median(&Nodes::Carry::Legs::up)}};
            report.total = {"total", route.time, median(&Nodes::Carry::Legs::total)};
            context.emit(Lattice::Value{text(report)});
        },
        {"from", "to", "size"});
    topology.action<std::string, std::string, std::string>(
        "route",
        [](Nodes::Router& self, Lattice::ActionContext& context, std::string from, std::string to, std::string size) {
            const auto& graph = self.graph();
            context.emit(
                Lattice::Value{text(graph, graph.route(domainOf(graph, from), domainOf(graph, to), bytesOf(size)))});
        },
        {"from", "to", "size"});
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
    syncTopologyTables();
}
