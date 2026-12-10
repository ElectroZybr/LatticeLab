#include "Manager.hpp"

#include <Lattice/Composition.hpp>
#include <lattice-tools/Exception.hpp>

namespace Telemetry {
namespace {
using Error = Lattice::Exception<Manager>;
} // namespace

const Channel* Manager::findChannel(Lattice::NodeId id) const noexcept {
    if (id == Lattice::InvalidNodeId) return nullptr;
    for (const auto& entry : channels_)
        if (entry.id == id) return entry.channel;
    return nullptr;
}

const Channel* Manager::findChannel(std::string_view name) const noexcept {
    if (name.empty()) return nullptr;
    for (const auto& entry : channels_)
        if (entry.name == name) return entry.channel;
    return nullptr;
}

void Manager::maintain() {
    for (const auto& entry : channels_)
        if (entry.channel) entry.channel->tick();
}

Lattice::NodeId Manager::addChannel(const std::string& name, const std::string& source, const std::string& mode) {
    if (!collection_) throw Error("Telemetry::Manager is not attached");
    if (name.empty()) throw Error("Channel name must not be empty");

    const Lattice::NodeId child = collection_.add(name, "Telemetry::Series");
    if (auto channel = collection_.find(name)) {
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
    if (!collection_) throw Error("Telemetry::Manager is not attached");
    if (!collection_.remove(name)) throw Error("Telemetry channel '{}' not found", name);
}

} // namespace Telemetry
