#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

/**
 @file Graph.hpp
 @brief Devices, the transports between their memories and the routes data takes: data only.

 A domain is memory of one device of one node. An edge is one transport in one direction; its
 cost depends on the size. A resource is what edges share — a bus, a network card — and divides
 its bandwidth among the transfers through it. An executor does work inside a domain — a thread
 pool, a GPU queue, a copy engine — and runs a few operations at once. Each node owns its piece and tells it whole
 (Summary, versioned); a graph holds its own piece and the pieces it was told. A piece not known
 can come from its owner as a segment. Nothing here moves bytes, knows transports or the network:
 the same model serves routing, placement and the forecast of a cluster that does not exist.
*/

namespace Topology {

using Seconds = std::chrono::duration<double>;
using DomainId = uint32_t;
using EdgeId = uint32_t;
using ResourceId = uint32_t;
using ExecutorId = uint32_t;

struct DomainName {
    std::string node;
    std::string device;
    bool operator==(const DomainName&) const = default;
};

struct Cost {
    Seconds latency{};
    /// Bytes per second of one transfer alone on the edge.
    double bandwidth = 0;
    /// Shared with other edges; the edge itself is shared by its own transfers.
    std::vector<ResourceId> resources;
    /// The target may read the source in place.
    bool alias = false;
    /// What carries the data, for people: `pcie`, `numa`, `lan`. Routes do not read it.
    std::string transport;
    /// Who does the work at each end: executors of the source and of the target domain.
    std::vector<ExecutorId> send, recv;

    /// Time of `bytes` alone: latency + bytes / bandwidth.
    Seconds time(uint64_t bytes) const { return latency + Seconds{double(bytes) / bandwidth}; }
};

/// Does work inside a domain: `pool`, `copy`, `compute`, `dma.up`, `nic`.
struct Executor {
    DomainId domain = 0;
    std::string name;
    /// Operations at once: threads of a pool, 1 for a queue or an engine.
    uint32_t slots = 1;
    /// Takes CPU threads.
    bool cpu = false;
};

/// What a bench measured on an edge; an empty value — not measured, the passport in `Cost` stands.
struct Measured {
    std::optional<Seconds> latency;
    std::optional<double> bandwidth;
    /// Flows both ways at once: 1 — neither slows the other, 0 — one waits for the other.
    std::optional<double> independence;
    bool operator==(const Measured&) const = default;
};

struct Edge {
    DomainId from = 0;
    DomainId to = 0;
    /// The passport: what the transport is said to give.
    Cost cost;
    Measured measured;
    /// An unusable edge stays in the graph and is not routed through (a transport refused it).
    bool usable = true;

    /// What routes count with: the measured value where there is one, else the passport.
    Seconds latency() const { return measured.latency.value_or(cost.latency); }
    double bandwidth() const { return measured.bandwidth.value_or(cost.bandwidth); }
    Seconds time(uint64_t bytes) const { return latency() + Seconds{double(bytes) / bandwidth()}; }
};

/// One step of a route; `edge` is empty for a step inside another node, given by its owner.
struct Hop {
    DomainName from;
    DomainName to;
    std::optional<EdgeId> edge;
    Seconds time{};
};

struct Route {
    std::vector<Hop> hops;
    Seconds time{};
    bool found = false;
};

/// A segment inside another node, as its owner computes it; nullopt — there is none.
using Segments = std::function<std::optional<Route>(const DomainName& from, const DomainName& to, uint64_t bytes)>;

/// A node's whole piece as it tells it: its domains and every edge leaving them, inside the node
/// and to others. Resources go by name — ids belong to one graph; a name is the teller's to keep
/// unique (`node1/nic0`). A later version replaces an earlier one.
struct Summary {
    struct Link {
        std::string from;
        DomainName to;
        Cost cost; // without resources and executors: they are named below
        Measured measured;
        std::vector<std::string> resources;
        std::vector<std::string> send, recv; // executors of `from` and of `to`
    };
    struct Resource {
        std::string name;
        double bandwidth = 0;
    };
    struct Executor {
        std::string device, name;
        uint32_t slots = 1;
        bool cpu = false;
        bool operator==(const Executor&) const = default;
    };
    std::string node;
    uint64_t version = 0;
    std::vector<std::string> devices;
    std::vector<Link> links;
    std::vector<Resource> resources;
    std::vector<Executor> executors;
};

/// Routes moving at once from time zero: finish time of each and of all.
struct Movement {
    Route route;
    uint64_t bytes = 0;
};
/// A task on an executor started at time zero; it shares the executor's slots.
struct Work {
    ExecutorId executor = 0;
    Seconds duration{};
};
struct Estimate {
    std::vector<Seconds> finish; // movements, then works
    Seconds total{};
};

class Graph {
public:
    /// `self` — the node whose inside this graph knows; others come by Summary.
    explicit Graph(std::string self = "self");

    const std::string& self() const noexcept { return self_; }

    /// The domain with this name; made when there is none.
    DomainId domain(const DomainName& name);
    std::optional<DomainId> find(const DomainName& name) const;
    const DomainName& name(DomainId domain) const;
    /// The domain and its edges leave the graph; ids of others stay.
    void remove(DomainId domain);
    std::vector<DomainId> domains() const;

    /// The resource with this name; `bandwidth` — bytes per second shared by its transfers. 0 leaves
    /// a known one as it is and makes a new one without a limit (setBandwidth removes a limit).
    ResourceId resource(const std::string& name, double bandwidth = 0);
    void setBandwidth(ResourceId resource, double bandwidth);

    /// The executor with this name in the domain, its slots and CPU use set; made when there is none.
    ExecutorId executor(DomainId domain, const std::string& name, uint32_t slots = 1, bool cpu = false);
    const Executor& executorAt(ExecutorId executor) const;
    std::vector<ExecutorId> executors(DomainId domain) const;

    /// `cost.send` must be executors of `from`, `cost.recv` — of `to`.
    EdgeId edge(DomainId from, DomainId to, Cost cost);
    const Edge& edgeAt(EdgeId edge) const;
    void setCost(EdgeId edge, Cost cost);
    /// A measured bandwidth must be above zero.
    void setMeasured(EdgeId edge, Measured measured);
    void setUsable(EdgeId edge, bool usable);
    void removeEdge(EdgeId edge);
    std::vector<EdgeId> edges() const;

    /// The fastest route of `bytes`, through other domains when it pays off. Another node's inside
    /// comes from `owner`: at the start, when `from` is there, and at the end, when `to` is.
    Route route(DomainId from, DomainId to, uint64_t bytes, const Segments& owner = {}) const;

    /// Movements and works started together. Movements share edges and resources; operations on one
    /// executor share its slots: a hop holds the executors of both ends while its bytes move.
    Estimate estimate(std::span<const Movement> movements, std::span<const Work> works = {}) const;

    /// This graph's own piece told to others; its version grows with every change of the piece.
    Summary summary() const;
    /// A newer piece of `summary.node` replaces the known one: its domains and the edges leaving
    /// them. False for a version not newer than the known.
    bool apply(const Summary& summary);
    /// The node's piece leaves the graph: it is lost or gone.
    void forget(const std::string& node);

private:
    struct DomainState {
        DomainName name;
        bool alive = true;
    };
    struct EdgeState {
        Edge edge;
        bool alive = true;
    };
    struct ResourceState {
        std::string name;
        double bandwidth = 0;
    };
    struct ExecutorState {
        Executor executor;
        bool alive = true;
    };

    void requireDomain(DomainId domain) const;
    void requireEdge(EdgeId edge) const;
    void requireResource(ResourceId resource) const;
    void requireExecutor(ExecutorId executor) const;
    void requireEnds(DomainId from, DomainId to, const Cost& cost) const;
    std::optional<ExecutorId> findExecutor(DomainId domain, const std::string& name) const;
    /// The executor leaves the graph and the ends of edges it worked at.
    void removeExecutor(ExecutorId executor);
    /// The own piece changed when `domain` is of the own node.
    void touch(DomainId domain);

    static std::string key(const DomainName& name) { return name.node + '\0' + name.device; }

    std::string self_;
    uint64_t version_ = 0;
    std::unordered_map<std::string, uint64_t> told_;
    std::unordered_map<std::string, DomainId> byName_;
    std::vector<DomainState> domains_;
    std::vector<EdgeState> edges_;
    std::vector<ResourceState> resources_;
    std::vector<ExecutorState> executors_;
    /// Outgoing edges of each domain, for the search.
    std::vector<std::vector<EdgeId>> outgoing_;
};

/// Read-only route cost query over the node/cluster topology graph (for Context consumers).
struct TopologyAPI {
    virtual ~TopologyAPI() = default;
    virtual std::optional<double> transferUs(std::string_view fromDevice, std::string_view toDevice,
                                             uint64_t bytes) const = 0;
};

}
