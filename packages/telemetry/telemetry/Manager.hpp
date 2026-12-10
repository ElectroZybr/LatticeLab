#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/NodeHandlers.hpp>

#include "Channel.hpp"

namespace Telemetry {

/// Coordinates child Telemetry::Channel nodes on the host maintain loop.
/// Channels are owned by the Lattice tree and supplied via `configure`.
class Manager {
public:
    struct ChannelEntry {
        Lattice::NodeId id = Lattice::InvalidNodeId;
        std::string name;
        Channel* channel = nullptr;
    };

    Manager() = default;

    void attach(Lattice::Collection<Channel> collection) noexcept { collection_ = collection; }

    void setChannels(std::vector<ChannelEntry> channels) { channels_ = std::move(channels); }
    size_t channelCount() const noexcept { return channels_.size(); }
    const Channel* findChannel(Lattice::NodeId id) const noexcept;
    const Channel* findChannel(std::string_view name) const noexcept;

    void maintain();
    Lattice::NodeId addChannel(const std::string& name, const std::string& source, const std::string& mode = {});
    void removeChannel(const std::string& name);

private:
    Lattice::Collection<Channel> collection_;
    std::vector<ChannelEntry> channels_;
};

} // namespace Telemetry
