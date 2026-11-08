#pragma once

#include <algorithm>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <topology/Graph.hpp>

namespace Nodes {

/// One direction of a link: the passport and what was measured.
struct LinkWay {
    std::string transport;
    Topology::Seconds latency{};
    double bandwidth = 0;
    Topology::Measured measured;
    bool usable = true;
};

/// Independent: each way has its whole bandwidth. Dependent: the ways share one resource, flows
/// both ways split it.
enum class Duplex { Independent, Dependent, OneWay };

/// Two domains joined by a transport; `back` is there when it goes both ways.
struct Link {
    Topology::DomainName from;
    Topology::DomainName to;
    LinkWay there;
    std::optional<LinkWay> back;
    /// What the graph expects of the two ways.
    Duplex duplex = Duplex::OneWay;
    /// What a measure found, when one did.
    std::optional<Duplex> observed;
};

/**
 @brief The edges of a graph as links: this node first, the inside of a node before what leaves it.

 Opposite edges of one transport make one link; a resource they share makes it dependent. Between nodes they make one
 link whatever they are called: each side knows only its own card.
*/
inline std::vector<Link> linksOf(const Topology::Graph& graph) {
    auto edges = graph.edges();
    std::ranges::sort(edges, {}, [&](Topology::EdgeId id) {
        const auto& edge = graph.edgeAt(id);
        const auto& from = graph.name(edge.from);
        const auto& to = graph.name(edge.to);
        return std::tuple{from.node != graph.self(), from.node, to.node != from.node, from.device, to.node, to.device};
    });
    const auto way = [&](Topology::EdgeId id) {
        const auto& edge = graph.edgeAt(id);
        return LinkWay{edge.cost.transport, edge.cost.latency, edge.cost.bandwidth, edge.measured, edge.usable};
    };

    std::vector<Link> links;
    std::set<Topology::EdgeId> used;
    for (const auto id : edges) {
        if (used.contains(id)) continue;
        used.insert(id);
        const auto& edge = graph.edgeAt(id);
        const auto& from = graph.name(edge.from);
        const auto& to = graph.name(edge.to);
        std::optional<Topology::EdgeId> opposite;
        for (const auto other : edges) {
            const auto& candidate = graph.edgeAt(other);
            if (used.contains(other) || candidate.from != edge.to || candidate.to != edge.from) continue;
            if (candidate.cost.transport == edge.cost.transport) {
                opposite = other;
                break;
            }
            if (from.node != to.node && !opposite) opposite = other;
        }
        Link link{from, to, way(id), {}};
        if (opposite) {
            used.insert(*opposite);
            link.back = way(*opposite);
            const auto& resources = graph.edgeAt(*opposite).cost.resources;
            const bool shared = std::ranges::any_of(
                edge.cost.resources, [&](Topology::ResourceId id) { return std::ranges::contains(resources, id); });
            link.duplex = shared ? Duplex::Dependent : Duplex::Independent;
            const auto independence =
                link.there.measured.independence ? link.there.measured.independence : link.back->measured.independence;
            if (independence) link.observed = *independence >= 0.5 ? Duplex::Independent : Duplex::Dependent;
        }
        links.push_back(std::move(link));
    }
    return links;
}

}
