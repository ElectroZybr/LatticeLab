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
    auto& nodes = *channel.runtime();
    channel->setOwner(node.id());
    channel->attach(nodes, nodes.ops.root(node.id()));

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

    auto& stats = channel->series().mutableStats();
    const ExportId countId = nodes.exports.accessor<int64_t>(
        node.id(), "count", [self = channel.get()] { return static_cast<int64_t>(self->series().stats().count); },
        [self = channel.get()](const int64_t& value) -> ParamResult {
            self->series().mutableStats().count = value < 0 ? 0u : static_cast<uint64_t>(value);
            return {};
        });
    nodes.exports.setUnit(countId, "count");
    nodes.exports.lock(countId, true);
    const ExportId droppedId = nodes.exports.accessor<int64_t>(
        node.id(), "dropped", [self = channel.get()] { return static_cast<int64_t>(self->stepQueue().dropped()); },
        [self = channel.get()](const int64_t& value) -> ParamResult {
            self->stepQueue().setDropped(value < 0 ? 0u : static_cast<uint64_t>(value));
            return {};
        });
    nodes.exports.setUnit(droppedId, "count");
    nodes.exports.lock(droppedId, true);
    const auto metricParam = [&](std::string_view name, double& field, auto read) {
        const ExportId id = nodes.exports.accessor<double>(
            node.id(), name, std::move(read), [self = channel.get(), &field](const double& value) -> ParamResult {
                (void)self->series().stats();
                field = value;
                return {};
            });
        nodes.exports.lock(id, true);
    };
    metricParam("last", stats.last, [self = channel.get()] { return self->series().stats().last; });
    metricParam("min", stats.min, [self = channel.get()] { return self->series().stats().min; });
    metricParam("max", stats.max, [self = channel.get()] { return self->series().stats().max; });
    metricParam("avg", stats.avg, [self = channel.get()] { return self->series().stats().avg; });
    metricParam("rate", stats.rate, [self = channel.get()] { return self->series().stats().rate; });

    channel.action("clear", &Telemetry::Channel::clear);
    channel.action<std::string>(
        "export", [](Telemetry::Channel& self, const std::string& path) { self.exportFile(path); }, {"path"});
    Lattice::exportTable(channel, channel->table());
    if (const auto setId = nodes.exports.find(node.id(), "set"); setId != InvalidExportId)
        nodes.exports.lock(setId, true);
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
    auto manager = root.construct<Telemetry::Manager>();
    auto& nodes = *manager.runtime();
    manager->attach(nodes, root.id());
    manager.onMaintain(&Telemetry::Manager::maintain);

    const ExportId channelsId = nodes.exports.accessor<int64_t>(
        root.id(), "channels", [self = manager.get()] { return static_cast<int64_t>(self->channelCount()); },
        [](const int64_t&) -> ParamResult { return {}; });
    nodes.exports.setUnit(channelsId, "count");
    nodes.exports.lock(channelsId, true);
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
    if (auto manager = root.self<Telemetry::Manager>()) manager->setChannels(root.children<Telemetry::Channel>());
}
