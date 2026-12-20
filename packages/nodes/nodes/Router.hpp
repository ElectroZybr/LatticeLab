#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <topology/Graph.hpp>

#include "TopologyTables.hpp"

namespace Nodes {

/**
 @brief This node's topology: its own piece built from its devices, other nodes' pieces as told.

 A device is a domain: a NUMA node (`cpu0`) or a GPU. Before edges are measured their costs are
 the defaults. Who works in a domain: a CPU has its thread pool — a copy through the CPU takes one
 of its threads — a GPU of WGPU one `compute` queue that copies too; an edge names who works at its
 ends. A network edge names none: the card's resources hold it, the socket copies are a small share
 of its time. A change of the devices changes only what changed: domains and edges of other
 nodes into this one stay. Plain C++, no runtime: the composition gives the devices.
*/
class Router final : public Topology::TopologyAPI {
public:
    /// What is known of a real link: replaces the default label and bandwidth.
    struct Link {
        std::string transport;
        /// Bytes per second each way; 0 — not known.
        double bandwidth = 0;
        bool operator==(const Link&) const = default;
    };

    struct Device {
        enum class Kind { Cpu, Gpu };
        std::string name;
        Kind kind = Kind::Cpu;
        std::optional<Link> link;
        /// Threads of a CPU's pool; 0 — not known, one.
        uint32_t threads = 0;
        bool operator==(const Device&) const = default;
    };

    /// The network card a node is reached through.
    struct Card {
        std::string name;
        Link link;
        /// One medium for both ways, as Wi-Fi: sending and receiving share it.
        bool shared = false;
    };

    /// Costs before measurements.
    struct Defaults {
        /// Host memory and a GPU; each GPU on a bus of its own, the two ways independent.
        Topology::Cost gpu{.latency = std::chrono::microseconds{10}, .bandwidth = 12e9, .transport = "pcie"};
        /// Between NUMA nodes, the two ways independent.
        Topology::Cost numa{.latency = std::chrono::microseconds{1}, .bandwidth = 20e9, .transport = "numa"};
        /// To another node: everything leaving a card shares its sending side, everything reaching
        /// it the receiving one. Ping and `measure` measure it.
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
        std::optional<Card> card;
    };

    Router(std::string node, Defaults defaults) : graph_(std::move(node)), defaults_(defaults) {}
    explicit Router(std::string node) : Router(std::move(node), Defaults{}) {}

    const Topology::Graph& graph() const noexcept { return graph_; }
    Topology::Graph& graph() noexcept { return graph_; }
    const std::string& node() const noexcept { return graph_.self(); }

    LinksTable& linksTable() noexcept { return linksTable_; }
    DomainsTable& domainsTable() noexcept { return domainsTable_; }
    const std::vector<LinkRow>& linkRows() const noexcept { return linksTable_.rows(); }
    uint64_t linksStamp() const noexcept { return linksTable_.stamp(); }
    const std::vector<DomainRow>& domainRows() const noexcept { return domainsTable_.rows(); }
    uint64_t domainsStamp() const noexcept { return domainsTable_.stamp(); }

    std::optional<double> transferUs(std::string_view fromDevice, std::string_view toDevice,
                                     uint64_t bytes) const override {
        if (fromDevice == toDevice || bytes == 0) return 0.0;
        const auto from = graph_.find({graph_.self(), std::string(fromDevice)});
        const auto to = graph_.find({graph_.self(), std::string(toDevice)});
        if (!from || !to) return std::nullopt;
        const auto route = graph_.route(*from, *to, bytes);
        return route.found ? std::optional<double>{route.time.count() * 1e6} : std::nullopt;
    }

    /// The devices of this node now; the first CPU is the host the GPUs hang on.
    void setDevices(const std::vector<Device>& devices) {
        if (devices == devices_) return;
        for (const auto& gone : devices_)
            if (std::ranges::find(devices, gone) == devices.end())
                if (auto domain = graph_.find({node(), gone.name})) graph_.remove(*domain);
        const auto host = std::ranges::find(devices, Device::Kind::Cpu, &Device::kind);
        const bool newHost = host != devices.end() && (hostName_ != host->name);
        for (const auto& device : devices) staff(device);
        for (const auto& device : devices) {
            const bool added = std::ranges::find(devices_, device) == devices_.end();
            if (!added && !newHost) continue;
            connect(device, host == devices.end() ? nullptr : &*host, devices);
        }
        hostName_ = host == devices.end() ? std::string{} : host->name;
        devices_ = devices;
    }

    const std::vector<Device>& devices() const noexcept { return devices_; }

    /// What a bench measured between the host and a device; a device unknown here is ignored.
    void setMeasured(const std::string& device, const Topology::Measured& toDevice,
                     const Topology::Measured& fromDevice) {
        const auto host = graph_.find({node(), hostName_});
        const auto target = graph_.find({node(), device});
        if (!host || !target) return;
        for (const auto edge : graph_.edges()) {
            const auto& at = graph_.edgeAt(edge);
            if (at.from == *host && at.to == *target) graph_.setMeasured(edge, toDevice);
            if (at.from == *target && at.to == *host) graph_.setMeasured(edge, fromDevice);
        }
    }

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
        // The receiving side is told by its node; here another node's is only named.
        const auto receiving = node() + "/net:rx";
        double fastest = 0;
        for (const auto& peer : peers) fastest = std::max(fastest, costOf(peer).bandwidth);
        if (fastest > 0) graph_.resource(receiving, fastest);
        for (const auto& peer : peers) {
            auto cost = costOf(peer);
            const auto sending = peer.card && peer.card->shared ? receiving
                                 : peer.card                    ? node() + "/net:" + peer.card->name + ":tx"
                                                                : node() + "/net:tx";
            cost.resources = {graph_.resource(sending, cost.bandwidth), graph_.resource(peer.node + "/net:rx")};
            auto known = network_.find(peer.node);
            if (known == network_.end())
                known = network_.emplace(peer.node, graph_.edge(host, graph_.domain({peer.node, "cpu0"}), cost)).first;
            const auto& passport = graph_.edgeAt(known->second).cost;
            if (passport.transport != cost.transport || passport.resources != cost.resources ||
                changed(passport.bandwidth, cost.bandwidth))
                graph_.setCost(known->second, cost);
            const auto& old = graph_.edgeAt(known->second).measured;
            const auto latency = [](auto value) {
                return value.transform([](auto seconds) { return seconds.count(); });
            };
            if (changed(latency(old.latency), latency(peer.latency)) || changed(old.bandwidth, peer.bandwidth))
                graph_.setMeasured(known->second, {.latency = peer.latency, .bandwidth = peer.bandwidth});
        }
    }

    static constexpr const char* Pool = "pool";
    static constexpr const char* Compute = "compute";

private:
    Topology::Cost costOf(const Peer& peer) const {
        auto cost = defaults_.network;
        if (peer.card) apply(cost, peer.card->link);
        return cost;
    }

    static void apply(Topology::Cost& cost, const Link& link) {
        if (!link.transport.empty()) cost.transport = link.transport;
        if (link.bandwidth > 0) cost.bandwidth = link.bandwidth;
    }

    void staff(const Device& device) {
        const auto domain = graph_.domain({node(), device.name});
        if (device.kind == Device::Kind::Gpu) return void(graph_.executor(domain, Compute));
        graph_.executor(domain, Pool, std::max(device.threads, 1u), true);
    }

    Topology::ExecutorId executor(Topology::DomainId domain, const char* name) {
        const auto executors = graph_.executors(domain);
        return *std::ranges::find(executors, name, [&](Topology::ExecutorId id) { return graph_.executorAt(id).name; });
    }

    // A device enters the graph with the edges to its host or to the other NUMA nodes.
    void connect(const Device& device, const Device* host, const std::vector<Device>& devices) {
        const auto domain = graph_.domain({node(), device.name});
        if (device.kind == Device::Kind::Gpu) {
            if (!host) return;
            const auto hostDomain = graph_.domain({node(), host->name});
            if (linked(hostDomain, domain)) return;
            auto cost = defaults_.gpu;
            if (device.link) apply(cost, *device.link);
            // WGPU: an upload is staged by a CPU thread and lands through the compute queue; a readback the other way.
            const auto copy = executor(hostDomain, Pool), compute = executor(domain, Compute);
            cost.send = {copy};
            cost.recv = {compute};
            graph_.edge(hostDomain, domain, cost);
            cost.send = {compute};
            cost.recv = {copy};
            graph_.edge(domain, hostDomain, cost);
            return;
        }
        for (const auto& other : devices) {
            if (other.kind != Device::Kind::Cpu || other.name == device.name) continue;
            const auto otherDomain = graph_.domain({node(), other.name});
            if (linked(domain, otherDomain)) continue;
            auto there = defaults_.numa, back = defaults_.numa;
            there.send = {executor(domain, Pool)};
            back.send = {executor(otherDomain, Pool)};
            graph_.edge(domain, otherDomain, there);
            graph_.edge(otherDomain, domain, back);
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
    LinksTable linksTable_;
    DomainsTable domainsTable_;
    Defaults defaults_;
    std::vector<Device> devices_;
    std::string hostName_;
    /// Edges to other nodes by their names.
    std::map<std::string, Topology::EdgeId> network_;
};

}
