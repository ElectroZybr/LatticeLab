#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <Lattice/kernel/BasicTable.hpp>
#include <lattice-tools/Exception.hpp>
#include <topology/Graph.hpp>

namespace Nodes {

/// Read-only snapshot table of topology links or domains for CLI `view` and Wgui panels.
class TopologyTable final : public Lattice::Table {
    using Error = Lattice::Exception<TopologyTable>;

    template<typename T>
    static bool sameTypedColumn(const Lattice::ColumnView& a, const Lattice::ColumnView& b, size_t rows) {
        const auto lhs = a.values<T>();
        const auto rhs = b.values<T>();
        for (size_t r = 0; r < rows; ++r)
            if (lhs[r] != rhs[r]) return false;
        return true;
    }

    static bool sameTable(const Lattice::BasicTable& a, const Lattice::BasicTable& b) {
        if (a.columns() != b.columns() || a.rows() != b.rows()) return false;
        const size_t rows = a.rows();
        for (size_t c = 0; c < a.columns(); ++c) {
            const auto colA = a.column(c);
            const auto colB = b.column(c);
            if (colA.name() != colB.name() || colA.type() != colB.type()) return false;
            if (colA.type().is<std::string>()) {
                if (!sameTypedColumn<std::string>(colA, colB, rows)) return false;
            } else if (colA.type().is<double>()) {
                if (!sameTypedColumn<double>(colA, colB, rows)) return false;
            } else if (colA.type().is<int64_t>()) {
                if (!sameTypedColumn<int64_t>(colA, colB, rows)) return false;
            } else if (colA.type().is<bool>()) {
                if (!sameTypedColumn<bool>(colA, colB, rows)) return false;
            } else {
                for (size_t r = 0; r < rows; ++r)
                    if (a.cell(c, r) != b.cell(c, r)) return false;
            }
        }
        return true;
    }

    static std::optional<Lattice::BinaryColumnType> binaryTypeOf(const Lattice::TableType& type) {
        using Bin = Lattice::BinaryColumnType;
        if (type.is<double>()) return Bin::F64;
        if (type.is<int64_t>()) return Bin::I64;
        if (type.is<bool>()) return Bin::Bool;
        if (type.is<std::string>()) return Bin::Utf8;
        return std::nullopt;
    }

    static void appendBytes(std::vector<std::byte>& out, const void* data, size_t bytes) {
        if (bytes == 0) return;
        const auto* ptr = static_cast<const std::byte*>(data);
        out.insert(out.end(), ptr, ptr + bytes);
    }

    static void pad8(std::vector<std::byte>& out) {
        const size_t rem = out.size() & size_t{7};
        if (rem != 0) out.insert(out.end(), size_t{8} - rem, std::byte{0});
    }

    void writeBinaryColumn(std::vector<std::byte>& out, size_t col, Lattice::BinaryColumnType kind, size_t begin,
                           size_t rowCount) const {
        const auto view = table_.column(col);
        switch (kind) {
        case Lattice::BinaryColumnType::F64:
            appendBytes(out, view.values<double>().data() + begin, rowCount * sizeof(double));
            pad8(out);
            return;
        case Lattice::BinaryColumnType::I64:
            appendBytes(out, view.values<int64_t>().data() + begin, rowCount * sizeof(int64_t));
            pad8(out);
            return;
        case Lattice::BinaryColumnType::Bool: {
            const auto values = view.values<bool>();
            for (size_t i = 0; i < rowCount; ++i) out.push_back(static_cast<std::byte>(values[begin + i] ? 1 : 0));
            pad8(out);
            return;
        }
        case Lattice::BinaryColumnType::Utf8: {
            const auto values = view.values<std::string>();
            std::vector<uint32_t> offsets(rowCount + 1, 0);
            for (size_t i = 0; i < rowCount; ++i)
                offsets[i + 1] = offsets[i] + static_cast<uint32_t>(values[begin + i].size());
            appendBytes(out, offsets.data(), offsets.size() * sizeof(uint32_t));
            for (size_t i = 0; i < rowCount; ++i) appendBytes(out, values[begin + i].data(), values[begin + i].size());
            pad8(out);
            return;
        }
        default: return;
        }
    }

public:
    TopologyTable() = default;

    size_t rows() const noexcept override { return table_.rows(); }
    size_t columns() const noexcept override { return table_.columns(); }
    Lattice::ColumnView column(size_t index) const override { return table_.column(index); }
    bool columnEditable(size_t) const noexcept override { return false; }

    void resize(size_t) override { throw Error("Topology table is read-only"); }

    uint64_t stamp() const noexcept { return stamp_; }

    /// Replaces the table snapshot when columns or cells differ; returns true if stamp advanced.
    bool replace(Lattice::BasicTable next) {
        if (sameTable(table_, next)) return false;
        table_ = std::move(next);
        ++stamp_;
        return true;
    }

    bool readBinaryWindow(size_t first, size_t count, std::vector<std::byte>& out, uint64_t& stamp) const override {
        if (stamp != 0 && stamp == stamp_) {
            out.clear();
            return true;
        }
        const size_t colCount = table_.columns();
        std::vector<Lattice::BinaryColumnType> kinds;
        kinds.reserve(colCount);
        for (size_t c = 0; c < colCount; ++c) {
            const auto encoded = binaryTypeOf(table_.column(c).type());
            if (!encoded) {
                out.clear();
                return false;
            }
            kinds.push_back(*encoded);
        }

        const size_t total = table_.rows();
        const size_t begin = std::min(total, first);
        const size_t rowCount = std::min(total - begin, count);
        out.clear();
        const uint32_t header[4]{static_cast<uint32_t>(total), static_cast<uint32_t>(begin),
                                 static_cast<uint32_t>(rowCount), static_cast<uint32_t>(colCount)};
        appendBytes(out, header, sizeof(header));
        for (const auto kind : kinds) out.push_back(static_cast<std::byte>(kind));
        pad8(out);
        for (size_t c = 0; c < colCount; ++c) writeBinaryColumn(out, c, kinds[c], begin, rowCount);
        stamp = stamp_;
        return true;
    }

protected:
    void* mutableElement(size_t, size_t) override { throw Error("Topology table is read-only"); }

private:
    Lattice::BasicTable table_;
    uint64_t stamp_ = 1;
};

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
inline bool syncLinksTable(TopologyTable& target, const Topology::Graph& graph,
                           const std::unordered_map<Topology::ResourceId, std::string>& extraResources = {}) {
    Lattice::BasicTable table;
    for (const auto* col : {"from", "to", "transport", "duplex", "observed"}) table.addColumn<std::string>(col);
    for (const auto* col : {"spec_gbps", "spec_us", "bench_gbps", "bench_us"}) table.addColumn<double>(col);
    table.addColumn<bool>("usable");
    table.addColumn<std::string>("resources");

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

        const double specGbps = detail::finiteOrZero(edge.cost.bandwidth / 1e9);
        const double specUs = detail::finiteOrZero(edge.cost.latency.count() * 1e6);
        const double benchGbps = edge.measured.bandwidth ? detail::finiteOrZero(*edge.measured.bandwidth / 1e9) : 0.0;
        const double benchUs = edge.measured.latency ? detail::finiteOrZero(edge.measured.latency->count() * 1e6) : 0.0;

        table.addRow(from.node + "." + from.device, to.node + "." + to.device, edge.cost.transport, std::move(duplex),
                     std::move(observed), specGbps, specUs, benchGbps, benchUs, edge.usable, std::move(resources));
    }
    return target.replace(std::move(table));
}

/// Builds and replaces `target` with one row per alive domain of `graph`. Returns true if changed.
inline bool syncDomainsTable(TopologyTable& target, const Topology::Graph& graph, const std::vector<DomainMeta>& meta) {
    Lattice::BasicTable table;
    for (const auto* col : {"id", "node", "device", "kind", "cluster", "executors", "status", "tree_path"})
        table.addColumn<std::string>(col);
    table.addColumn<bool>("virtual");

    auto domains = graph.domains();
    std::ranges::sort(domains, {}, [&](Topology::DomainId id) {
        const auto& name = graph.name(id);
        return std::tuple{name.node != graph.self(), name.node, name.device};
    });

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
        std::string kind = entry && !entry->kind.empty()                        ? entry->kind
                           : (hasCpuExecutor || name.device.starts_with("cpu")) ? std::string{"cpu"}
                                                                                : std::string{"gpu"};
        std::string cluster = entry ? entry->cluster : std::string{};
        std::string status = entry && !entry->status.empty() ? entry->status : std::string{"remote"};
        std::string treePath = entry ? entry->treePath : std::string{};
        const bool isVirtual = entry ? entry->isVirtual : false;

        table.addRow(name.node + "." + name.device, name.node, name.device, std::move(kind), std::move(cluster),
                     std::move(executors), std::move(status), std::move(treePath), isVirtual);
    }
    return target.replace(std::move(table));
}

} // namespace Nodes
