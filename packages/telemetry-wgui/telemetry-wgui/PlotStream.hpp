#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/NodeSystem.hpp>
#include <telemetry/Channel.hpp>
#include <wgui/DataStream.hpp>

namespace TelemetryWgui {

/// Binary header sent at the start of every PlotStream frame (64 bytes, little-endian, 8-byte aligned):
///   u32 pointCount, u32 flags (bit 0 = connected), u64 totalCount,
///   f64 last, f64 min, f64 max, f64 avg, f64 rate, u64 dropped,
/// followed by `pointCount` f64 X values and `pointCount` f64 Y values.
struct PlotHeader {
    uint32_t pointCount = 0;
    uint32_t flags = 0;
    uint64_t totalCount = 0;
    double last = 0.0;
    double min = 0.0;
    double max = 0.0;
    double avg = 0.0;
    double rate = 0.0;
    uint64_t dropped = 0;
};
static_assert(sizeof(PlotHeader) == 64);

/// Streams downsampled 1D TimeSeries data and summary stats of a Telemetry::Channel over Wgui::DataStreamAPI.
class PlotStream final : public DataStreamAPI {
public:
    PlotStream() = default;
    PlotStream(Lattice::NodeSystem& nodes, Lattice::NodeId root) noexcept : nodes_(&nodes), root_(root) {}

    void attach(Lattice::NodeSystem& nodes, Lattice::NodeId root) noexcept {
        nodes_ = &nodes;
        root_ = root;
    }

    void configure(const std::string& paramsJson) override;
    bool poll(std::vector<std::byte>& out, uint64_t& stamp) override;

private:
    const Telemetry::Channel* resolveChannel() const;

    Lattice::NodeSystem* nodes_ = nullptr;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    Lattice::NodeId channelNode_ = Lattice::InvalidNodeId;
    std::string channelName_;
    uint32_t maxPoints_ = 1024;
    uint64_t configVersion_ = 1;
    std::vector<Telemetry::Sample> scratch_;
};

} // namespace TelemetryWgui
