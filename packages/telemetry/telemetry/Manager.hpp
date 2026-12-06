#pragma once

#include <string>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/NodeSystem.hpp>

#include "Channel.hpp"

namespace Telemetry {

/// Coordinates child Telemetry::Channel nodes on the host maintain loop.
/// Channels are owned by the Lattice tree and supplied via `configure`.
class Manager {
public:
    Manager() = default;

    void attach(Lattice::NodeSystem& nodes, Lattice::NodeId owner) noexcept {
        nodes_ = &nodes;
        owner_ = owner;
    }

    void setChannels(std::vector<Channel*> channels) { channels_ = std::move(channels); }
    size_t channelCount() const noexcept { return channels_.size(); }

    void maintain();
    Lattice::NodeId addChannel(const std::string& name, const std::string& source, const std::string& mode = {});
    void removeChannel(const std::string& name);

private:
    Lattice::NodeSystem* nodes_ = nullptr;
    Lattice::NodeId owner_ = Lattice::InvalidNodeId;
    std::vector<Channel*> channels_;
};

} // namespace Telemetry
