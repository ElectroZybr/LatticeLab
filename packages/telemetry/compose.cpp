#include <Lattice/Composition.hpp>

#include <cstdint>
#include <optional>
#include <string>

#include "telemetry/Channel.hpp"
#include "telemetry/Manager.hpp"

namespace {
using namespace Lattice;

auto composeChannel(NodeBuild& node) {
    auto channel = node.construct<Telemetry::Channel>();
    channel->setOwner(node.id());
    channel->attach(node.exports(), node.tree(), node.statuses(), node.tree().root(node.id()));

    channel.param("source", &Telemetry::Channel::source, &Telemetry::Channel::setSource);
    channel.param("x_source", &Telemetry::Channel::xSource, &Telemetry::Channel::setXSource);
    channel.param("x_scale", &Telemetry::Channel::xScale, &Telemetry::Channel::setXScale).choices({"time", "index"});
    channel.param("mode", &Telemetry::Channel::mode, &Telemetry::Channel::setMode)
        .choices({"periodic", "on_change", "step"});
    channel.param("period_ms", &Telemetry::Channel::periodMs, &Telemetry::Channel::setPeriodMs)
        .range(0.0, 1000.0)
        .unit("ms");
    channel.param("capacity", &Telemetry::Channel::capacity, &Telemetry::Channel::setCapacity)
        .range(16, 65536)
        .unit("count");
    channel.param("enabled", &Telemetry::Channel::enabled);
    channel.status(channel->status);

    channel
        .param("count",
               [](const Telemetry::Channel& self) { return static_cast<int64_t>(self.series().stats().count); })
        .unit("count");
    channel
        .param("dropped",
               [](const Telemetry::Channel& self) { return static_cast<int64_t>(self.stepQueue().dropped()); })
        .unit("count");
    channel.param("last", [](const Telemetry::Channel& self) { return self.series().stats().last; });
    channel.param("min", [](const Telemetry::Channel& self) { return self.series().stats().min; });
    channel.param("max", [](const Telemetry::Channel& self) { return self.series().stats().max; });
    channel.param("avg", [](const Telemetry::Channel& self) { return self.series().stats().avg; });
    channel.param("rate", [](const Telemetry::Channel& self) { return self.series().stats().rate; });

    channel.action("clear", &Telemetry::Channel::clear);
    channel.action<std::string>(
        "export", [](Telemetry::Channel& self, const std::string& path) { self.exportFile(path); }, {"path"});
    Lattice::exportTable(channel, channel->table());
    if (const auto setId = node.exports().find(node.id(), "set"); setId != InvalidExportId)
        (void)node.exports().setLocked(setId, true);
    return channel;
}

void configureChannel(NodeConfigure node) {
    if (auto channel = node.self<Telemetry::Channel>()) channel->setSinks(node.children<Telemetry::SinkAPI>());
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Telemetry::Channel, composeChannel>("Series", configureChannel),
};

} // namespace

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Telemetry",
    .name = "Telemetry",
    .description = "Non-intrusive observation of exports, node statuses, and pipeline steps into time series",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    auto manager = root.constructShared<Telemetry::Manager>();
    manager->attach(root.collection<Telemetry::Channel>());
    manager.onMaintain(&Telemetry::Manager::maintain);

    manager.param("channels", [](const Telemetry::Manager& self) { return static_cast<int64_t>(self.channelCount()); })
        .unit("count");
    manager.action<std::string, std::string, std::optional<std::string>>(
        "add",
        [](Telemetry::Manager& self, ActionContext& context, const std::string& name, const std::string& source,
           std::optional<std::string> mode) {
            const NodeId id = self.addChannel(name, source, mode.value_or(""));
            context.emit(Value{static_cast<int64_t>(id)});
        },
        {"name", "source", "mode"});
    manager.action("remove", &Telemetry::Manager::removeChannel, {"name"});
}

extern "C" void configure(NodeConfigure root) {
    if (auto manager = root.self<Telemetry::Manager>()) {
        std::vector<Telemetry::Manager::ChannelEntry> entries;
        for (const auto& entry : root.childNodes<Telemetry::Channel>())
            entries.push_back({entry.node.id(), std::string{entry.node.name()}, entry.object});
        manager->setChannels(std::move(entries));
    }
}
