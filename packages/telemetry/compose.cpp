#include <Lattice/Composition.hpp>

#include <cstdint>
#include <optional>
#include <string>

#include "telemetry/Channel.hpp"
#include "telemetry/Manager.hpp"

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Telemetry",
    .name = "Telemetry",
    .description = "Non-intrusive observation of exports, node statuses, and pipeline steps into time series",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
};

namespace {

using namespace Lattice;

auto composeChannel(NodeBuild& node) {
    auto channel = node.construct<Telemetry::Channel>();
    channel->setOwner(node.id());
    channel->attach(node.exports(), node.tree(), node.statuses(), node.tree().root(node.id()));
    channel.status(channel->status);

    channel.param("source", &Telemetry::Channel::source).setter(&Telemetry::Channel::setSource);
    channel.param("x_source", &Telemetry::Channel::xSource).setter(&Telemetry::Channel::setXSource);
    channel.param("x_scale", &Telemetry::Channel::xScale)
        .setter(&Telemetry::Channel::setXScale)
        .choices({"time", "index"});
    channel.param("mode", &Telemetry::Channel::mode)
        .setter(&Telemetry::Channel::setMode)
        .choices({"periodic", "on_change", "step"});
    channel.param("period_ms", &Telemetry::Channel::periodMs)
        .setter(&Telemetry::Channel::setPeriodMs)
        .range(0.0, 1000.0)
        .unit("ms");
    channel.param("capacity", &Telemetry::Channel::capacity)
        .setter(&Telemetry::Channel::setCapacity)
        .range(16, 65536)
        .unit("count");
    channel.param("enabled", &Telemetry::Channel::enabled);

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

    channel.table("samples", channel->series())
        .stamp(&Telemetry::TimeSeries::stamp)
        .span("x", &Telemetry::TimeSeries::rawX)
        .span("y", &Telemetry::TimeSeries::rawY);

    channel.action("clear", &Telemetry::Channel::clear);
    channel.action("export", &Telemetry::Channel::exportFile, {"path"});
    return channel;
}

void configureChannel(NodeConfigure node) {
    if (auto channel = node.self<Telemetry::Channel>()) channel->setSinks(node.children<Telemetry::SinkAPI>());
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) { pkg.impl<composeChannel>("Series", configureChannel); }

extern "C" void compose(Lattice::NodeBuild root) {
    auto manager = root.construct<Telemetry::Manager>().share();
    manager->attach(root.collection<Telemetry::Channel>());
    manager.onMaintain(&Telemetry::Manager::maintain);

    manager.param("channels", [](const Telemetry::Manager& self) { return static_cast<int64_t>(self.channelCount()); })
        .unit("count");
    manager.action("add",
                   [](Telemetry::Manager& self, const std::string& name, const std::string& source,
                      std::optional<std::string> mode) { return self.addChannel(name, source, mode.value_or("")); },
                   {"name", "source", "mode"});
    manager.action("remove", &Telemetry::Manager::removeChannel, {"name"});
}

extern "C" void configure(Lattice::NodeConfigure root) {
    if (auto manager = root.self<Telemetry::Manager>()) {
        std::vector<Telemetry::Manager::ChannelEntry> entries;
        for (const auto& entry : root.childNodes<Telemetry::Channel>())
            entries.push_back({entry.node.id(), std::string{entry.node.name()}, entry.object});
        manager->setChannels(std::move(entries));
    }
}
