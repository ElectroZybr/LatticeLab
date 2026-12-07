#include "PlotStream.hpp"

#include <algorithm>
#include <cstring>

#include <nlohmann/json.hpp>

namespace TelemetryWgui {
namespace {

constexpr uint32_t MinPoints = 16;
constexpr uint32_t MaxPointsLimit = 8192;
constexpr uint32_t FlagConnected = 1u << 0;

void appendBytes(std::vector<std::byte>& out, const void* data, size_t size) {
    const auto* bytes = static_cast<const std::byte*>(data);
    out.insert(out.end(), bytes, bytes + size);
}

uint64_t mixStamp(uint64_t configVersion, uint64_t seriesStamp, uint32_t flags) noexcept {
    // Non-zero stamp combining config changes, series writes, and connection state.
    const uint64_t value = (configVersion * 1315423911ull) ^ (seriesStamp << 1) ^ uint64_t { flags };
    return value == 0 ? 1 : value;
}

} // namespace

void PlotStream::configure(const std::string& paramsJson) {
    auto json = nlohmann::json::parse(paramsJson, nullptr, false);
    if (!json.is_object()) return;

    if (const auto it = json.find("channel"); it != json.end()) {
        if (it->is_number_unsigned() || it->is_number_integer()) {
            const int64_t id = it->get<int64_t>();
            channelNode_ = id >= 0 ? static_cast<Lattice::NodeId>(id) : Lattice::InvalidNodeId;
            channelName_.clear();
        } else if (it->is_string()) {
            channelName_ = it->get<std::string>();
            channelNode_ = Lattice::InvalidNodeId;
        } else {
            channelNode_ = Lattice::InvalidNodeId;
            channelName_.clear();
        }
    }
    if (const auto it = json.find("maxPoints"); it != json.end() && it->is_number_integer()) {
        const int64_t requested = it->get<int64_t>();
        maxPoints_ = static_cast<uint32_t>(std::clamp<int64_t>(requested, MinPoints, MaxPointsLimit));
    }
    ++configVersion_;
}

const Telemetry::Channel* PlotStream::resolveChannel() const {
    if (!nodes_) return nullptr;
    const auto bp = nodes_->blueprints.find<Telemetry::Channel>();
    if (bp == Lattice::InvalidBlueprintId) return nullptr;

    if (channelNode_ != Lattice::InvalidNodeId) {
        const auto* node = nodes_->registry.get(channelNode_);
        if (!node || node->state != Lattice::NodeState::Active) return nullptr;
        return static_cast<const Telemetry::Channel*>(nodes_->query.resolve(channelNode_, bp));
    }
    if (channelName_.empty()) return nullptr;

    for (const Lattice::NodeId id : nodes_->ops.collectTree(root_)) {
        const auto* node = nodes_->registry.get(id);
        if (!node || node->state != Lattice::NodeState::Active || node->name != channelName_) continue;
        if (auto* channel = static_cast<const Telemetry::Channel*>(nodes_->query.resolve(id, bp))) return channel;
    }
    return nullptr;
}

bool PlotStream::poll(std::vector<std::byte>& out, uint64_t& stamp) {
    const Telemetry::Channel* channel = resolveChannel();
    if (!channel) {
        const uint64_t emptyStamp = mixStamp(configVersion_, 0, 0);
        if (stamp == emptyStamp) {
            out.clear();
            return true;
        }
        stamp = emptyStamp;
        PlotHeader header{};
        out.clear();
        out.reserve(sizeof(PlotHeader));
        appendBytes(out, &header, sizeof(header));
        return true;
    }

    const uint32_t flags = channel->connected() ? FlagConnected : 0u;
    const uint64_t currentStamp = mixStamp(configVersion_, channel->series().stamp(), flags);
    if (stamp == currentStamp) {
        out.clear();
        return true;
    }
    stamp = currentStamp;

    channel->series().downsample(maxPoints_, scratch_);
    const Telemetry::Stats stats = channel->series().stats();
    const PlotHeader header{
        .pointCount = static_cast<uint32_t>(scratch_.size()),
        .flags = flags,
        .totalCount = stats.count,
        .last = stats.last,
        .min = stats.min,
        .max = stats.max,
        .avg = stats.avg,
        .rate = stats.rate,
        .dropped = channel->stepQueue().dropped(),
    };

    out.clear();
    out.reserve(sizeof(PlotHeader) + scratch_.size() * sizeof(double) * 2);
    appendBytes(out, &header, sizeof(header));
    for (const auto& s : scratch_) appendBytes(out, &s.x, sizeof(s.x));
    for (const auto& s : scratch_) appendBytes(out, &s.y, sizeof(s.y));
    return true;
}

} // namespace TelemetryWgui
