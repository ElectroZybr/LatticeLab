#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/Value.hpp>
#include <topology/Graph.hpp>

#include "TopologyTables.hpp"

namespace Nodes {

/// Parsed virtual cluster topology (`nodes` + `links`) ready to apply to a `Topology::Graph`.
struct VirtualTopology {
    struct UnusableEdge {
        Topology::DomainName from;
        Topology::DomainName to;
        std::string transport;
    };

    std::vector<std::string> nodes;
    std::vector<Topology::Summary> pieces;
    std::vector<DomainMeta> meta;
    std::vector<UnusableEdge> unusable;
    std::vector<std::string> resourceNames;
    std::unordered_map<std::string, double> resourceBandwidths;
};

namespace detail {

inline const Lattice::Value* findField(const Lattice::Object& obj, std::string_view key) {
    const auto it = obj.find(std::string{key});
    return it == obj.end() ? nullptr : &it->second;
}

inline const Lattice::Object& requireObjectField(const Lattice::Object& obj, std::string_view key,
                                                 std::string_view context) {
    using Error = Lattice::Exception<VirtualTopology>;
    const auto* val = findField(obj, key);
    if (!val || !val->is<Lattice::Object>()) throw Error("{}: '{}' must be a table/object", context, key);
    return val->require<Lattice::Object>();
}

inline std::string requireStringField(const Lattice::Object& obj, std::string_view key, std::string_view context) {
    using Error = Lattice::Exception<VirtualTopology>;
    const auto* val = findField(obj, key);
    if (!val || !val->is<std::string>()) throw Error("{}: '{}' must be a string", context, key);
    const auto& str = val->require<std::string>();
    if (str.empty()) throw Error("{}: '{}' cannot be empty", context, key);
    return str;
}

inline std::string optionalStringField(const Lattice::Object& obj, std::string_view key, std::string_view fallback,
                                       std::string_view context) {
    using Error = Lattice::Exception<VirtualTopology>;
    const auto* val = findField(obj, key);
    if (!val) return std::string{fallback};
    if (!val->is<std::string>()) throw Error("{}: '{}' must be a string", context, key);
    return val->require<std::string>();
}

inline bool optionalBoolField(const Lattice::Object& obj, std::string_view key, bool fallback,
                              std::string_view context) {
    using Error = Lattice::Exception<VirtualTopology>;
    const auto* val = findField(obj, key);
    if (!val) return fallback;
    if (!val->is<bool>()) throw Error("{}: '{}' must be a bool", context, key);
    return val->get<bool>();
}

inline std::optional<double> optionalNumberField(const Lattice::Object& obj, std::string_view key,
                                                 std::string_view context) {
    using Error = Lattice::Exception<VirtualTopology>;
    const auto* val = findField(obj, key);
    if (!val) return std::nullopt;
    double number = 0.0;
    if (val->is<double>())
        number = val->get<double>();
    else if (val->is<int64_t>())
        number = static_cast<double>(val->get<int64_t>());
    else
        throw Error("{}: '{}' must be a number", context, key);
    if (!std::isfinite(number)) throw Error("{}: '{}' must be finite", context, key);
    return number;
}

inline std::vector<std::string> optionalStringListField(const Lattice::Object& obj, std::string_view key,
                                                        std::string_view context) {
    using Error = Lattice::Exception<VirtualTopology>;
    std::vector<std::string> out;
    const auto* val = findField(obj, key);
    if (!val) return out;
    if (!val->is<Lattice::Array>()) throw Error("{}: '{}' must be an array of strings", context, key);
    for (const auto& item : val->require<Lattice::Array>()) {
        if (!item.is<std::string>() || item.require<std::string>().empty())
            throw Error("{}: '{}' entries must be non-empty strings", context, key);
        out.push_back(item.require<std::string>());
    }
    return out;
}

inline std::pair<std::string, std::string> splitDomainRef(std::string_view text, std::string_view context) {
    using Error = Lattice::Exception<VirtualTopology>;
    const auto dot = text.find('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 >= text.size())
        throw Error("{}: '{}' must be in 'node.device' form", context, text);
    return {std::string{text.substr(0, dot)}, std::string{text.substr(dot + 1)}};
}

} // namespace detail

/// Parses `nodes` and `links` from a virtual topology document; rejects invalid schemas or collisions with `selfNode`.
inline VirtualTopology parseVirtualTopology(const Lattice::Object& root, std::string_view selfNode, uint64_t version) {
    using Error = Lattice::Exception<VirtualTopology>;

    const auto& nodesObj = detail::requireObjectField(root, "nodes", "virtual topology");
    if (nodesObj.empty()) throw Error("virtual topology: 'nodes' cannot be empty");

    VirtualTopology result;
    std::map<std::string, Topology::Summary> summaries;
    std::map<std::pair<std::string, std::string>, std::string> deviceKinds;
    std::set<std::string> knownResources;

    for (const auto& [nodeName, nodeVal] : nodesObj) {
        if (nodeName.empty()) throw Error("virtual topology: node name cannot be empty");
        if (nodeName == selfNode) throw Error("virtual topology: node '{}' collides with self node", nodeName);
        if (!nodeVal.is<Lattice::Object>()) throw Error("virtual topology: nodes.{} must be an object", nodeName);
        const auto& nodeObj = nodeVal.require<Lattice::Object>();
        const auto nodeCtx = std::format("nodes.{}", nodeName);

        const std::string cluster = detail::optionalStringField(nodeObj, "cluster", "", nodeCtx);
        const std::string status = detail::optionalStringField(nodeObj, "status", "up", nodeCtx);
        const auto& devicesObj = detail::requireObjectField(nodeObj, "devices", nodeCtx);
        if (devicesObj.empty()) throw Error("{}: 'devices' cannot be empty", nodeCtx);

        Topology::Summary summary;
        summary.node = nodeName;
        summary.version = version;

        for (const auto& [devName, devVal] : devicesObj) {
            if (devName.empty()) throw Error("{}: device name cannot be empty", nodeCtx);
            if (!devVal.is<Lattice::Object>())
                throw Error("{}.devices.{}: device entry must be an object", nodeCtx, devName);
            const auto& devObj = devVal.require<Lattice::Object>();
            const auto devCtx = std::format("{}.devices.{}", nodeCtx, devName);

            const std::string defaultKind = devName.starts_with("cpu") ? "cpu" : "gpu";
            const std::string kind = detail::optionalStringField(devObj, "kind", defaultKind, devCtx);
            if (kind != "cpu" && kind != "gpu") throw Error("{}: kind '{}' must be 'cpu' or 'gpu'", devCtx, kind);

            const auto threadsOpt = detail::optionalNumberField(devObj, "threads", devCtx);
            uint32_t slots = kind == "cpu" ? 16u : 1u;
            if (threadsOpt) {
                if (*threadsOpt < 1.0) throw Error("{}: 'threads' must be >= 1", devCtx);
                slots = static_cast<uint32_t>(*threadsOpt);
            }

            summary.devices.push_back(devName);
            summary.executors.push_back({devName, kind == "cpu" ? "pool" : "compute", slots, kind == "cpu"});
            deviceKinds.emplace(std::pair{nodeName, devName}, kind);
            result.meta.push_back({nodeName, devName, kind, cluster, status, {}, true});
        }

        std::ranges::sort(summary.devices);
        result.nodes.push_back(nodeName);
        summaries.emplace(nodeName, std::move(summary));
    }
    std::ranges::sort(result.nodes);

    if (const auto* linksVal = detail::findField(root, "links")) {
        if (!linksVal->is<Lattice::Array>()) throw Error("virtual topology: 'links' must be an array");
        const auto& linksArr = linksVal->require<Lattice::Array>();

        const auto recordResource = [&](const std::string& nodeName, const std::string& resName, double bandwidth) {
            if (knownResources.insert(resName).second) result.resourceNames.push_back(resName);
            auto [it, inserted] = result.resourceBandwidths.emplace(resName, bandwidth);
            if (!inserted) it->second = std::max(it->second, bandwidth);
            summaries.at(nodeName).resources.push_back({resName, bandwidth});
        };

        for (size_t i = 0; i < linksArr.size(); ++i) {
            const auto linkCtx = std::format("links[{}]", i);
            if (!linksArr[i].is<Lattice::Object>()) throw Error("{}: link entry must be an object", linkCtx);
            const auto& linkObj = linksArr[i].require<Lattice::Object>();

            const auto fromId = detail::requireStringField(linkObj, "from", linkCtx);
            const auto toId = detail::requireStringField(linkObj, "to", linkCtx);
            if (fromId == toId) throw Error("{}: self-link '{}' -> '{}' is not allowed", linkCtx, fromId, toId);

            const auto [fromNode, fromDev] = detail::splitDomainRef(fromId, linkCtx);
            const auto [toNode, toDev] = detail::splitDomainRef(toId, linkCtx);
            const auto fromKindIt = deviceKinds.find({fromNode, fromDev});
            if (fromKindIt == deviceKinds.end()) throw Error("{}: unknown 'from' device '{}'", linkCtx, fromId);
            const auto toKindIt = deviceKinds.find({toNode, toDev});
            if (toKindIt == deviceKinds.end()) throw Error("{}: unknown 'to' device '{}'", linkCtx, toId);

            const std::string transport = detail::optionalStringField(linkObj, "transport", "link", linkCtx);
            const std::string duplex = detail::optionalStringField(linkObj, "duplex", "independent", linkCtx);
            if (duplex != "independent" && duplex != "dependent" && duplex != "one-way")
                throw Error("{}: unsupported duplex '{}'", linkCtx, duplex);

            const double gbps = detail::optionalNumberField(linkObj, "gbps", linkCtx).value_or(12.0);
            if (!(gbps > 0.0)) throw Error("{}: 'gbps' must be > 0", linkCtx);
            const double us = detail::optionalNumberField(linkObj, "us", linkCtx).value_or(10.0);
            if (us < 0.0) throw Error("{}: 'us' must be >= 0", linkCtx);
            const bool usable = detail::optionalBoolField(linkObj, "usable", true, linkCtx);

            Topology::Measured measured;
            if (const auto benchGbps = detail::optionalNumberField(linkObj, "bench_gbps", linkCtx)) {
                if (!(*benchGbps > 0.0)) throw Error("{}: 'bench_gbps' must be > 0", linkCtx);
                measured.bandwidth = *benchGbps * 1e9;
            }
            if (const auto benchUs = detail::optionalNumberField(linkObj, "bench_us", linkCtx)) {
                if (*benchUs < 0.0) throw Error("{}: 'bench_us' must be >= 0", linkCtx);
                measured.latency = Topology::Seconds{*benchUs * 1e-6};
            }
            if (const auto ind = detail::optionalNumberField(linkObj, "independence", linkCtx)) {
                if (*ind < 0.0 || *ind > 1.0) throw Error("{}: 'independence' must be in [0, 1]", linkCtx);
                measured.independence = *ind;
            }

            std::vector<std::string> forwardResources = detail::optionalStringListField(linkObj, "resources", linkCtx);
            std::vector<std::string> backResources =
                detail::optionalStringListField(linkObj, "resources_back", linkCtx);

            const double bandwidthBps = gbps * 1e9;
            if (duplex == "dependent") {
                if (forwardResources.empty())
                    forwardResources.push_back(std::format("{}/shared:{}:{}<->{}", fromNode, transport, fromId, toId));
                if (backResources.empty()) backResources = forwardResources;
            } else if (duplex == "independent" && backResources.empty()) {
                for (const auto& res : forwardResources) backResources.push_back(res + ":back");
            }

            Topology::Cost cost;
            cost.latency = Topology::Seconds{us * 1e-6};
            cost.bandwidth = bandwidthBps;
            cost.transport = transport;

            const bool intraNode = (fromNode == toNode);
            const auto execName = [](std::string_view kind) -> std::string {
                return kind == "cpu" ? "pool" : "compute";
            };
            const std::vector<std::string> sendExecs =
                intraNode ? std::vector<std::string>{execName(fromKindIt->second)} : std::vector<std::string>{};
            const std::vector<std::string> recvExecs =
                intraNode ? std::vector<std::string>{execName(toKindIt->second)} : std::vector<std::string>{};

            for (const auto& res : forwardResources) recordResource(fromNode, res, bandwidthBps);
            summaries.at(fromNode).links.push_back(Topology::Summary::Link{
                fromDev, {toNode, toDev}, cost, measured, forwardResources, sendExecs, recvExecs});
            if (!usable) result.unusable.push_back({{fromNode, fromDev}, {toNode, toDev}, transport});

            if (duplex != "one-way") {
                for (const auto& res : backResources) recordResource(toNode, res, bandwidthBps);
                summaries.at(toNode).links.push_back(Topology::Summary::Link{
                    toDev, {fromNode, fromDev}, cost, measured, backResources, recvExecs, sendExecs});
                if (!usable) result.unusable.push_back({{toNode, toDev}, {fromNode, fromDev}, transport});
            }
        }
    }

    for (auto& [_, summary] : summaries) result.pieces.push_back(std::move(summary));
    return result;
}

/// Replaces `previousNodes` in `graph` with `next` and returns resource id -> name mappings for display.
inline std::unordered_map<Topology::ResourceId, std::string>
applyVirtualTopology(Topology::Graph& graph, const std::vector<std::string>& previousNodes,
                     const VirtualTopology& next) {
    for (const auto& oldNode : previousNodes) {
        if (oldNode != graph.self()) graph.forget(oldNode);
    }
    for (const auto& [name, bandwidth] : next.resourceBandwidths) {
        if (bandwidth > 0.0) graph.setBandwidth(graph.resource(name, bandwidth), bandwidth);
    }
    for (const auto& piece : next.pieces) graph.apply(piece);
    for (const auto& disabled : next.unusable) {
        for (const auto edgeId : graph.edges()) {
            const auto& edge = graph.edgeAt(edgeId);
            if (graph.name(edge.from) == disabled.from && graph.name(edge.to) == disabled.to &&
                edge.cost.transport == disabled.transport)
                graph.setUsable(edgeId, false);
        }
    }
    std::unordered_map<Topology::ResourceId, std::string> names;
    for (const auto& resName : next.resourceNames) names.emplace(graph.resource(resName, 0), resName);
    return names;
}

} // namespace Nodes
