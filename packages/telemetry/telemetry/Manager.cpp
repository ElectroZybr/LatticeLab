#include "Manager.hpp"

#include <lattice-tools/Exception.hpp>

namespace Telemetry {
namespace {
using Error = Lattice::Exception<Manager>;
} // namespace

void Manager::maintain() {
    for (Channel* channel : channels_)
        if (channel) channel->tick();
}

Lattice::NodeId Manager::addChannel(const std::string& name, const std::string& source, const std::string& mode) {
    if (!nodes_ || owner_ == Lattice::InvalidNodeId) throw Error("Telemetry::Manager is not attached");
    if (name.empty()) throw Error("Channel name must not be empty");

    const auto bp = nodes_->blueprints.resolve("Telemetry::Series");
    if (bp == Lattice::InvalidBlueprintId) throw Error("Telemetry::Series implementation is not registered");

    const Lattice::NodeId child = nodes_->builder.add(owner_, bp, name);
    const auto channelBp = nodes_->blueprints.find<Channel>();
    if (auto* channel = static_cast<Channel*>(nodes_->query.resolve(child, channelBp))) {
        if (!mode.empty()) {
            if (const auto rejected = channel->setMode(mode); !rejected)
                throw Error("Invalid mode '{}': {}", mode, rejected.rejection().message);
        }
        if (!source.empty()) {
            if (const auto rejected = channel->setSource(source); !rejected)
                throw Error("Invalid source '{}': {}", source, rejected.rejection().message);
        }
    }
    return child;
}

void Manager::removeChannel(const std::string& name) {
    if (!nodes_ || owner_ == Lattice::InvalidNodeId) throw Error("Telemetry::Manager is not attached");
    Lattice::NodeId child = Lattice::InvalidNodeId;
    for (const Lattice::NodeId id : nodes_->registry.children(owner_)) {
        if (nodes_->registry.require(id).name == name) {
            child = id;
            break;
        }
    }
    if (child == Lattice::InvalidNodeId) throw Error("Telemetry channel '{}' not found", name);
    nodes_->builder.del(owner_, child);
}

} // namespace Telemetry
