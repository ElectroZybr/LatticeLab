#include <Lattice/Composition.hpp>

#include <optional>
#include <string>

#include "journal/Journal.hpp"

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Journal",
    .name = "Journal",
    .description = "Structured message journal, notification state, and filters over Lattice::Message",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
};

namespace {

using namespace Lattice;

using Error = Exception<Journal::Manager>;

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

extern "C" void compose(Lattice::NodeBuild root) {
    auto manager = root.construct<Journal::Manager>();
    manager.onMaintain(&Journal::Manager::maintain);

    manager.param("limit", &Journal::Manager::limit)
        .setter(&Journal::Manager::setLimit)
        .range(int64_t{1}, int64_t{1000})
        .unit("count");
    manager.param("deduplicate", &Journal::Manager::deduplicate);
    manager.param("includeScopes", &Journal::Manager::includeScopes).setter(&Journal::Manager::setIncludeScopes);
    const std::vector<std::string> levelChoices(Journal::LevelPresets.begin(), Journal::LevelPresets.end());
    manager.param("logLevels", &Journal::Manager::logLevels)
        .setter(&Journal::Manager::setLogLevels)
        .choices(levelChoices);
    manager.param("notifyLevels", &Journal::Manager::notifyLevels)
        .setter(&Journal::Manager::setNotifyLevels)
        .choices(levelChoices);
    manager.param("systemLevels", &Journal::Manager::systemLevels)
        .setter(&Journal::Manager::setSystemLevels)
        .choices(levelChoices);
    manager.param("mutedSources", &Journal::Manager::mutedSources).setter(&Journal::Manager::setMutedSources);
    manager.param("allowedSources", &Journal::Manager::allowedSources).setter(&Journal::Manager::setAllowedSources);

    manager.param("totalCount", [](const Journal::Manager& self) { return static_cast<int64_t>(self.totalCount()); })
        .unit("count")
        .watch(manager->revision);
    manager.param("unreadCount", [](const Journal::Manager& self) { return static_cast<int64_t>(self.unreadCount()); })
        .unit("count")
        .watch(manager->revision);
    manager
        .param("unreadWarnings",
               [](const Journal::Manager& self) { return static_cast<int64_t>(self.unreadWarnings()); })
        .unit("count")
        .watch(manager->revision);
    manager
        .param("unreadErrors", [](const Journal::Manager& self) { return static_cast<int64_t>(self.unreadErrors()); })
        .unit("count")
        .watch(manager->revision);
    manager.param("activeCount", [](const Journal::Manager& self) { return static_cast<int64_t>(self.activeCount()); })
        .unit("count")
        .watch(manager->revision);

    using Entry = Journal::Entry;
    manager.table("entries", &Journal::Manager::entries)
        .stamp(&Journal::Manager::stamp)
        .column("id", [](const Entry& e) { return static_cast<int64_t>(e.id); })
        .column("time", &Entry::time)
        .column("level", [](const Entry& e) { return Lattice::messageLevelName(e.level); })
        .column("source", &Entry::source)
        .column("text", &Entry::text)
        .column("code", &Entry::code)
        .column("location", &Entry::location)
        .column("count", [](const Entry& e) { return static_cast<int64_t>(e.count); })
        .column("state", [](const Entry& e) -> std::string_view {
            return e.active ? "active" : (e.unread ? "unread" : "read");
        });

    manager.action("markRead", &Journal::Manager::markRead);
    manager.action("dismiss", &Journal::Manager::dismiss, {"id"});
    manager.action("dismissAll", &Journal::Manager::dismissAll);
    manager.action("clear", &Journal::Manager::clear);

    manager.action("active", [](Journal::Manager& self) {
        self.maintain();
        Array rows;
        const auto items = self.activeEntries();
        rows.reserve(items.size());
        for (const auto& entry : items) rows.push_back(entryToValue(entry));
        return rows;
    });

    manager.action("recent",
                   [](Journal::Manager& self, std::optional<int64_t> limit) {
                       self.maintain();
                       const size_t count = limit && *limit > 0 ? static_cast<size_t>(*limit) : size_t{20};
                       Array rows;
                       const auto items = self.recentEntries(count);
                       rows.reserve(items.size());
                       for (const auto& entry : items) rows.push_back(entryToValue(entry));
                       return rows;
                   },
                   {"limit"});

    manager.action(
        "post",
        [](Journal::Manager&, std::string_view level, std::string_view text, std::optional<std::string> source) {
            if (const auto res = Journal::Manager::post(
                    level, text, source ? std::string_view{*source} : std::string_view{"Journal"});
                !res)
                throw Error("{}", res.rejection().message);
        },
        {"level", "text", "source"});
}
