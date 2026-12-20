#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <topology/Graph.hpp>

namespace Nodes {

struct LinkRow {
    std::string from;
    std::string to;
    std::string transport;
    std::string duplex;
    std::string observed;
    double specGbps = 0.0;
    double specUs = 0.0;
    double benchGbps = 0.0;
    double benchUs = 0.0;
    bool usable = false;
    std::string resources;

    bool operator==(const LinkRow&) const = default;
};

struct DomainRow {
    std::string id;
    std::string node;
    std::string device;
    std::string kind;
    std::string cluster;
    std::string executors;
    std::string status;
    std::string treePath;
    bool isVirtual = false;

    bool operator==(const DomainRow&) const = default;
};

/// Чистое хранилище снимка строк топологии без зависимостей от `Lattice::Table`.
template<class Row>
class SnapshotTable {
public:
    const std::vector<Row>& rows() const noexcept { return rows_; }
    size_t size() const noexcept { return rows_.size(); }
    uint64_t stamp() const noexcept { return stamp_; }

    /// Replaces the snapshot when rows differ; returns true if stamp advanced.
    bool replace(std::vector<Row> next) {
        if (next == rows_) return false;
        rows_ = std::move(next);
        ++stamp_;
        return true;
    }

private:
    std::vector<Row> rows_;
    uint64_t stamp_ = 1;
};

using LinksTable = SnapshotTable<LinkRow>;
using DomainsTable = SnapshotTable<DomainRow>;

/// Extra metadata supplied by composition for each domain (or whole remote node when `device` is empty).
struct DomainMeta {
    std::string node;
    std::string device;
    std::string kind;
    std::string cluster;
    std::string status;
    std::string treePath;
    bool isVirtual = false;
};

namespace detail {

inline double finiteOrZero(double value) { return std::isfinite(value) ? value : 0.0; }

inline std::unordered_map<Topology::ResourceId, std::string> knownResourceNames(const Topology::Graph& graph) {
    std::unordered_map<Topology::ResourceId, std::string> names;
    const auto summary = graph.summary();
    size_t summaryIndex = 0;
    for (const auto edgeId : graph.edges()) {
        const auto& edge = graph.edgeAt(edgeId);
        if (graph.name(edge.from).node != graph.self()) continue;
        if (summaryIndex >= summary.links.size()) break;
        const auto& sumLink = summary.links[summaryIndex++];
        const size_t count = std::min(edge.cost.resources.size(), sumLink.resources.size());
        for (size_t i = 0; i < count; ++i) names.try_emplace(edge.cost.resources[i], sumLink.resources[i]);
    }
    return names;
}

inline std::optional<Topology::EdgeId> findOppositeEdge(const Topology::Graph& graph,
                                                        const std::vector<Topology::EdgeId>& edges,
                                                        const Topology::Edge& edge, const Topology::DomainName& from,
                                                        const Topology::DomainName& to) {
    std::optional<Topology::EdgeId> fallback;
    for (const auto other : edges) {
        const auto& candidate = graph.edgeAt(other);
        if (candidate.from != edge.to || candidate.to != edge.from) continue;
        if (candidate.cost.transport == edge.cost.transport) return other;
        if (from.node != to.node && !fallback) fallback = other;
    }
    return fallback;
}

inline const DomainMeta* findDomainMeta(const std::vector<DomainMeta>& meta, const Topology::DomainName& domain) {
    const DomainMeta* nodeFallback = nullptr;
    for (const auto& entry : meta) {
        if (entry.node != domain.node) continue;
        if (entry.device == domain.device) return &entry;
        if (entry.device.empty() && !nodeFallback) nodeFallback = &entry;
    }
    return nodeFallback;
}

} // namespace detail

/// Builds and replaces `target` with one row per directed edge of `graph`. Returns true if changed.
inline bool syncLinksTable(LinksTable& target, const Topology::Graph& graph,
                           const std::unordered_map<Topology::ResourceId, std::string>& extraResources = {}) {
    auto edges = graph.edges();
    std::ranges::sort(edges, {}, [&](Topology::EdgeId id) {
        const auto& edge = graph.edgeAt(id);
        const auto& from = graph.name(edge.from);
        const auto& to = graph.name(edge.to);
        return std::tuple{from.node != graph.self(), from.node, to.node != from.node, from.device, to.node, to.device,
                          edge.cost.transport};
    });
    auto resourceNames = detail::knownResourceNames(graph);
    for (const auto& [id, name] : extraResources) resourceNames.try_emplace(id, name);

    std::vector<LinkRow> rows;
    rows.reserve(edges.size());
    for (const auto edgeId : edges) {
        const auto& edge = graph.edgeAt(edgeId);
        const auto& from = graph.name(edge.from);
        const auto& to = graph.name(edge.to);
        const auto oppositeId = detail::findOppositeEdge(graph, edges, edge, from, to);

        std::string duplex = "one-way";
        std::string observed;
        if (oppositeId) {
            const auto& opp = graph.edgeAt(*oppositeId);
            const bool shared = std::ranges::any_of(edge.cost.resources, [&](Topology::ResourceId res) {
                return std::ranges::contains(opp.cost.resources, res);
            });
            duplex = shared ? "dependent" : "independent";
            const auto ind = edge.measured.independence ? edge.measured.independence : opp.measured.independence;
            if (ind) observed = *ind >= 0.5 ? "independent" : "dependent";
        }

        std::string resources;
        for (const auto res : edge.cost.resources) {
            if (!resources.empty()) resources += ", ";
            const auto found = resourceNames.find(res);
            resources += found != resourceNames.end() ? found->second : std::format("resource#{}", res);
        }

        rows.push_back(LinkRow{
            .from = from.node + "." + from.device,
            .to = to.node + "." + to.device,
            .transport = edge.cost.transport,
            .duplex = std::move(duplex),
            .observed = std::move(observed),
            .specGbps = detail::finiteOrZero(edge.cost.bandwidth / 1e9),
            .specUs = detail::finiteOrZero(edge.cost.latency.count() * 1e6),
            .benchGbps = edge.measured.bandwidth ? detail::finiteOrZero(*edge.measured.bandwidth / 1e9) : 0.0,
            .benchUs = edge.measured.latency ? detail::finiteOrZero(edge.measured.latency->count() * 1e6) : 0.0,
            .usable = edge.usable,
            .resources = std::move(resources),
        });
    }
    return target.replace(std::move(rows));
}

/// Builds and replaces `target` with one row per alive domain of `graph`. Returns true if changed.
inline bool syncDomainsTable(DomainsTable& target, const Topology::Graph& graph, const std::vector<DomainMeta>& meta) {
    auto domains = graph.domains();
    std::ranges::sort(domains, {}, [&](Topology::DomainId id) {
        const auto& name = graph.name(id);
        return std::tuple{name.node != graph.self(), name.node, name.device};
    });

    std::vector<DomainRow> rows;
    rows.reserve(domains.size());
    for (const auto domainId : domains) {
        const auto& name = graph.name(domainId);
        const auto* entry = detail::findDomainMeta(meta, name);
        bool hasCpuExecutor = false;
        std::string executors;
        for (const auto execId : graph.executors(domainId)) {
            const auto& exec = graph.executorAt(execId);
            hasCpuExecutor |= exec.cpu;
            if (!executors.empty()) executors += ", ";
            executors += exec.name;
            if (exec.slots > 1) executors += std::format(" ×{}", exec.slots);
            if (exec.cpu) executors += " (cpu)";
        }
        rows.push_back(DomainRow{
            .id = name.node + "." + name.device,
            .node = name.node,
            .device = name.device,
            .kind = entry && !entry->kind.empty()                        ? entry->kind
                    : (hasCpuExecutor || name.device.starts_with("cpu")) ? std::string{"cpu"}
                                                                         : std::string{"gpu"},
            .cluster = entry ? entry->cluster : std::string{},
            .executors = std::move(executors),
            .status = entry && !entry->status.empty() ? entry->status : std::string{"remote"},
            .treePath = entry ? entry->treePath : std::string{},
            .isVirtual = entry ? entry->isVirtual : false,
        });
    }
    return target.replace(std::move(rows));
}

} // namespace Nodes
