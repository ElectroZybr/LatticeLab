#pragma once

#include <control/Wire.hpp>
#include <topology/Graph.hpp>

namespace Nodes {

/// A node's piece of the topology on the wire of Control: Topology knows no wire, Nodes does.
struct PieceWire {
    static Control::Bytes encode(const Topology::Summary& piece) {
        Control::Bytes out;
        Control::Writer writer{out};
        writer.string(piece.node);
        writer.u64(piece.version);
        writer.u32(uint32_t(piece.devices.size()));
        for (const auto& device : piece.devices) writer.string(device);
        writer.u32(uint32_t(piece.resources.size()));
        for (const auto& resource : piece.resources) {
            writer.string(resource.name);
            writer.f64(resource.bandwidth);
        }
        writer.u32(uint32_t(piece.links.size()));
        for (const auto& link : piece.links) {
            writer.string(link.from);
            writer.string(link.to.node);
            writer.string(link.to.device);
            writer.f64(link.cost.latency.count());
            writer.f64(link.cost.bandwidth);
            writer.boolean(link.cost.alias);
            writer.string(link.cost.transport);
            measured(writer, link.measured.latency.transform([](auto latency) { return latency.count(); }));
            measured(writer, link.measured.bandwidth);
            measured(writer, link.measured.independence);
            writer.u32(uint32_t(link.resources.size()));
            for (const auto& resource : link.resources) writer.string(resource);
        }
        return out;
    }

    /// Throws on bytes that are no piece.
    static Topology::Summary decode(std::span<const std::byte> bytes) {
        Control::Reader reader{bytes};
        Topology::Summary piece{.node = reader.string(), .version = reader.u64()};
        for (auto count = reader.count(4); count > 0; --count) piece.devices.push_back(reader.string());
        for (auto count = reader.count(12); count > 0; --count) {
            auto name = reader.string();
            piece.resources.push_back({std::move(name), reader.f64()});
        }
        for (auto count = reader.count(37); count > 0; --count) {
            Topology::Summary::Link link{.from = reader.string()};
            link.to.node = reader.string();
            link.to.device = reader.string();
            link.cost.latency = Topology::Seconds{reader.f64()};
            link.cost.bandwidth = reader.f64();
            link.cost.alias = reader.boolean();
            link.cost.transport = reader.string();
            if (auto latency = measured(reader)) link.measured.latency = Topology::Seconds{*latency};
            link.measured.bandwidth = measured(reader);
            link.measured.independence = measured(reader);
            for (auto names = reader.count(4); names > 0; --names) link.resources.push_back(reader.string());
            piece.links.push_back(std::move(link));
        }
        reader.finish();
        return piece;
    }

private:
    static void measured(Control::Writer& writer, std::optional<double> value) {
        writer.boolean(value.has_value());
        if (value) writer.f64(*value);
    }
    static std::optional<double> measured(Control::Reader& reader) {
        if (!reader.boolean()) return std::nullopt;
        return reader.f64();
    }
};

}
