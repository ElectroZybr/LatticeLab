#include <Lattice/Composition.hpp>

#include <array>
#include <format>
#include <optional>
#include <string>

#include "journal/Journal.hpp"

namespace {
using namespace Lattice;

using Error = Exception<Journal::Manager>;

ExportId registerReadOnlyCount(NodeSystem& nodes, NodeId id, std::string_view name, auto getter) {
    const auto exportId = nodes.exports.accessor<int64_t>(
        id, std::string{name}, std::move(getter),
        [msg = std::format("{} is read-only", name)](const int64_t&) { return reject(ParamError::Invalid, msg); });
    nodes.exports.setUnit(exportId, "count");
    nodes.exports.lock(exportId, true);
    return exportId;
}

Value entryToValue(const Journal::Entry& entry) {
    Object obj;
    obj.emplace("id", Value{static_cast<int64_t>(entry.id)});
    obj.emplace("timestampMs", Value{entry.timestampMs});
    obj.emplace("time", Value{entry.time});
    obj.emplace("level", Value{std::string{messageLevelName(entry.level)}});
    obj.emplace("source", Value{entry.source});
    obj.emplace("text", Value{entry.text});
    obj.emplace("code", Value{entry.code});
    obj.emplace("location", Value{entry.location});
    obj.emplace("count", Value{static_cast<int64_t>(entry.count)});
    obj.emplace("unread", Value{entry.unread});
    obj.emplace("active", Value{entry.active});
    obj.emplace("systemNotified", Value{entry.systemNotified});
    return Value{std::move(obj)};
}

} // namespace

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Journal",
    .name = "Journal",
    .description = "Structured message journal, notification state, and filters over Lattice::Message",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
};

extern "C" void compose(NodeBuild root) {
    auto manager = root.construct<Journal::Manager>();
    auto& nodes = *manager.runtime();
    manager.onMaintain(&Journal::Manager::maintain);

    manager.param("limit", &Journal::Manager::limit, &Journal::Manager::setLimit).range(1.0, 1000.0).unit("count");
    manager.param("deduplicate", &Journal::Manager::deduplicate);
    manager.param("includeScopes", &Journal::Manager::includeScopes, &Journal::Manager::setIncludeScopes);
    const std::vector<std::string> levelChoices(Journal::LevelPresets.begin(), Journal::LevelPresets.end());
    manager.param("logLevels", &Journal::Manager::logLevels, &Journal::Manager::setLogLevels).choices(levelChoices);
    manager.param("notifyLevels", &Journal::Manager::notifyLevels, &Journal::Manager::setNotifyLevels)
        .choices(levelChoices);
    manager.param("systemLevels", &Journal::Manager::systemLevels, &Journal::Manager::setSystemLevels)
        .choices(levelChoices);
    manager.param("mutedSources", &Journal::Manager::mutedSources, &Journal::Manager::setMutedSources);
    manager.param("allowedSources", &Journal::Manager::allowedSources, &Journal::Manager::setAllowedSources);

    const std::array<ExportId, 5> countIds = {
        registerReadOnlyCount(nodes, root.id(), "totalCount",
                              [self = manager.get()] { return static_cast<int64_t>(self->totalCount()); }),
        registerReadOnlyCount(nodes, root.id(), "unreadCount",
                              [self = manager.get()] { return static_cast<int64_t>(self->unreadCount()); }),
        registerReadOnlyCount(nodes, root.id(), "unreadWarnings",
                              [self = manager.get()] { return static_cast<int64_t>(self->unreadWarnings()); }),
        registerReadOnlyCount(nodes, root.id(), "unreadErrors",
                              [self = manager.get()] { return static_cast<int64_t>(self->unreadErrors()); }),
        registerReadOnlyCount(nodes, root.id(), "activeCount",
                              [self = manager.get()] { return static_cast<int64_t>(self->activeCount()); }),
    };

    manager->setOnChanged([&nodes, countIds] {
        for (ExportId id : countIds) nodes.exports.markChanged(id);
    });

    manager.action("markRead", &Journal::Manager::markRead);
    manager.action<int64_t>(
        "dismiss", [](Journal::Manager& self, ActionContext& ctx, int64_t id) { ctx.emit(Value{self.dismiss(id)}); },
        {"id"});
    manager.action("dismissAll", &Journal::Manager::dismissAll);
    manager.action("clear", &Journal::Manager::clear);

    manager.action("active", [](Journal::Manager& self, ActionContext& ctx) {
        self.maintain();
        Array rows;
        const auto items = self.activeEntries();
        rows.reserve(items.size());
        for (const auto& entry : items) rows.push_back(entryToValue(entry));
        ctx.emit(Value{std::move(rows)});
    });

    manager.action<std::optional<int64_t>>(
        "recent",
        [](Journal::Manager& self, ActionContext& ctx, std::optional<int64_t> limit) {
            self.maintain();
            const size_t count = limit && *limit > 0 ? static_cast<size_t>(*limit) : size_t{20};
            Array rows;
            const auto items = self.recentEntries(count);
            rows.reserve(items.size());
            for (const auto& entry : items) rows.push_back(entryToValue(entry));
            ctx.emit(Value{std::move(rows)});
        },
        {"limit"});

    manager.action<std::string, std::string, std::optional<std::string>>(
        "post",
        [](Journal::Manager&, ActionContext&, const std::string& level, const std::string& text,
           std::optional<std::string> source) {
            if (const auto res = Journal::Manager::post(
                    level, text, source ? std::string_view{*source} : std::string_view{"Journal"});
                !res)
                throw Error("{}", res.rejection().message);
        },
        {"level", "text", "source"});

    Lattice::exportTable(manager, manager->table());
}
