#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <topology/Graph.hpp>

namespace Nodes {

/**
 @brief This node's topology: its own piece built from its devices, other nodes' pieces as told.

 A device is a domain: a NUMA node (`cpu0`) or a GPU. Before edges are measured their costs are
 the defaults. A change of the devices changes only what changed: domains and edges of other
 nodes into this one stay. Plain C++, no runtime: the composition gives the devices.
*/
class Router {
public:
    struct Device {
        enum class Kind { Cpu, Gpu };
        std::string name;
        Kind kind = Kind::Cpu;
        bool operator==(const Device&) const = default;
    };

    /// Costs before measurements.
    struct Defaults {
        /// Host memory and a GPU, each way; each GPU on a bus of its own.
        Topology::Cost gpu{.latency = std::chrono::microseconds{10}, .bandwidth = 12e9, .transport = "pcie"};
        /// Between NUMA nodes, each way, sharing one interconnect.
        Topology::Cost numa{.latency = std::chrono::microseconds{1}, .bandwidth = 20e9, .transport = "numa"};
        /// To another node, each way; all of them share the network card. Ping and databench measure it.
        Topology::Cost network{.latency = std::chrono::microseconds{100}, .bandwidth = 1.25e8, .transport = "lan"};
        /// A new measured latency or bandwidth of a network edge counts from this share of the old
        /// one: ping jitter makes no new version.
        double hysteresis = 0.2;
    };

    /// Another ready node: its host is `cpu0`, as the host of every node; measured values, empty — not yet.
    struct Peer {
        std::string node;
        std::optional<Topology::Seconds> latency;
        /// Bytes per second each way.
        std::optional<double> bandwidth;
    };

    Router(std::string node, Defaults defaults) : graph_(std::move(node)), defaults_(defaults) {}
    explicit Router(std::string node) : Router(std::move(node), Defaults{}) {}

    const Topology::Graph& graph() const noexcept { return graph_; }
    Topology::Graph& graph() noexcept { return graph_; }
    const std::string& node() const noexcept { return graph_.self(); }

    /// The devices of this node now; the first CPU is the host the GPUs hang on.
    void setDevices(const std::vector<Device>& devices) {
        if (devices == devices_) return;
        for (const auto& gone : devices_)
            if (std::ranges::find(devices, gone) == devices.end())
                if (auto domain = graph_.find({node(), gone.name})) graph_.remove(*domain);
        const auto host = std::ranges::find(devices, Device::Kind::Cpu, &Device::kind);
        const bool newHost = host != devices.end() && (hostName_ != host->name);
        for (const auto& device : devices) {
            const bool added = std::ranges::find(devices_, device) == devices_.end();
            if (!added && !newHost) continue;
            connect(device, host == devices.end() ? nullptr : &*host, devices);
        }
        hostName_ = host == devices.end() ? std::string{} : host->name;
        devices_ = devices;
    }

    const std::vector<Device>& devices() const noexcept { return devices_; }

    /// The ready nodes now: an edge from this host to each; a node no longer ready loses its edge.
    void setPeers(const std::vector<Peer>& peers) {
        // An edge goes with its node, and with a domain forgotten or replaced under it.
        for (auto it = network_.begin(); it != network_.end();) {
            const bool ready = std::ranges::find(peers, it->first, &Peer::node) != peers.end();
            const bool alive = aliveEdge(it->second);
            if (ready && alive) {
                ++it;
                continue;
            }
            if (alive) graph_.removeEdge(it->second);
            it = network_.erase(it);
        }
        if (hostName_.empty()) return;
        const auto host = graph_.domain({node(), hostName_});
        auto cost = defaults_.network;
        cost.resources = {graph_.resource(node() + "/net", defaults_.network.bandwidth)};
        for (const auto& peer : peers) {
            auto known = network_.find(peer.node);
            if (known == network_.end())
                known = network_.emplace(peer.node, graph_.edge(host, graph_.domain({peer.node, "cpu0"}), cost)).first;
            const auto& old = graph_.edgeAt(known->second).measured;
            const auto latency = [](auto value) {
                return value.transform([](auto seconds) { return seconds.count(); });
            };
            if (changed(latency(old.latency), latency(peer.latency)) || changed(old.bandwidth, peer.bandwidth))
                graph_.setMeasured(known->second, {.latency = peer.latency, .bandwidth = peer.bandwidth});
        }
    }

private:
    // A device enters the graph with the edges to its host or to the other NUMA nodes.
    void connect(const Device& device, const Device* host, const std::vector<Device>& devices) {
        const auto domain = graph_.domain({node(), device.name});
        if (device.kind == Device::Kind::Gpu) {
            if (!host) return;
            const auto hostDomain = graph_.domain({node(), host->name});
            if (linked(hostDomain, domain)) return;
            auto cost = defaults_.gpu;
            cost.resources = {graph_.resource(node() + "/pcie:" + device.name, defaults_.gpu.bandwidth)};
            graph_.edge(hostDomain, domain, cost);
            graph_.edge(domain, hostDomain, cost);
            return;
        }
        auto cost = defaults_.numa;
        cost.resources = {graph_.resource(node() + "/numa", defaults_.numa.bandwidth)};
        for (const auto& other : devices) {
            if (other.kind != Device::Kind::Cpu || other.name == device.name) continue;
            const auto otherDomain = graph_.domain({node(), other.name});
            if (linked(domain, otherDomain)) continue;
            graph_.edge(domain, otherDomain, cost);
            graph_.edge(otherDomain, domain, cost);
        }
        if (host && host->name == device.name)
            for (const auto& gpu : devices)
                if (gpu.kind == Device::Kind::Gpu) connect(gpu, host, devices);
    }

    bool changed(std::optional<double> old, std::optional<double> now) const {
        if (!old || !now) return old.has_value() != now.has_value();
        return std::abs(*now - *old) > defaults_.hysteresis * std::max(std::abs(*old), 1e-12);
    }

    bool aliveEdge(Topology::EdgeId edge) const { return std::ranges::contains(graph_.edges(), edge); }

    bool linked(Topology::DomainId from, Topology::DomainId to) const {
        for (const auto edge : graph_.edges())
            if (graph_.edgeAt(edge).from == from && graph_.edgeAt(edge).to == to) return true;
        return false;
    }

    Topology::Graph graph_;
    Defaults defaults_;
    std::vector<Device> devices_;
    std::string hostName_;
    /// Edges to other nodes by their names.
    std::map<std::string, Topology::EdgeId> network_;
};

}
