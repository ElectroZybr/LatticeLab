#include "BarCatalog.hpp"
#include "TitleBarWidget.hpp"

#include <Lattice/kernel/NodeViews.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <lattice-logger/Logger.hpp>
#include <memory>
#include <stdio/IOSubsystem.hpp>
#include <stdio/Json.hpp>
#include <tuple>
#include <unordered_set>

namespace Wgui {
namespace {
using Lattice::NodeId;
using Lattice::NodeState;
using nlohmann::json;

std::string lowercase(std::string value) {
    std::ranges::transform(value, value.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return value;
}

bool supportedExtension(const std::filesystem::path& file) {
    const auto ext = lowercase(file.extension().string());
    return ext == ".toml" || ext == ".yaml" || ext == ".yml" || ext == ".json";
}

size_t pathDepth(const std::filesystem::path& relative) {
    size_t depth = 0;
    for (const auto& _ : relative) ++depth;
    return depth > 0 ? depth - 1 : 0;
}

std::string textField(const json& fields, std::string_view key, const std::string& fallback = {}) {
    if (const auto it = fields.find(key); it != fields.end() && it->is_string()) return it->get<std::string>();
    return fallback;
}

bool boolField(const json& fields, std::string_view key, bool fallback) {
    if (const auto it = fields.find(key); it != fields.end() && it->is_boolean()) return it->get<bool>();
    return fallback;
}

int64_t intField(const json& fields, std::string_view key, int64_t fallback = 0) {
    if (const auto it = fields.find(key); it != fields.end() && it->is_number_integer()) return it->get<int64_t>();
    return fallback;
}

std::vector<std::string> splitMenuPath(std::string_view path) {
    std::vector<std::string> parts;
    while (!path.empty()) {
        const auto slash = path.find('/');
        const auto segment = path.substr(0, slash);
        if (!segment.empty()) parts.emplace_back(segment);
        if (slash == std::string_view::npos) break;
        path.remove_prefix(slash + 1);
    }
    return parts;
}

Lattice::ExportId resolveExport(const Lattice::TreeView& tree, Lattice::NodeSystem& nodes, const ExportsView& exports,
                                NodeId from, std::string_view path, Lattice::ExportKind kind) {
    if (!path.starts_with('/')) return Lattice::InvalidExportId;
    const auto slash = path.rfind('/');
    const auto owner = slash == 0 ? tree.root(from) : BarCatalog::resolveNodePath(tree, from, path.substr(0, slash));
    if (owner == Lattice::InvalidNodeId) return Lattice::InvalidExportId;
    const auto id = nodes.exports.find(owner, path.substr(slash + 1));
    return exports.kind(id) == kind ? id : Lattice::InvalidExportId;
}

bool conditionMet(const Lattice::TreeView& tree, Lattice::NodeSystem& nodes, const ExportsView& exports, NodeId from,
                  std::string_view path) {
    if (path.empty()) return true;
    if (BarCatalog::resolveNodePath(tree, from, path) != Lattice::InvalidNodeId) return true;
    if (!path.starts_with('/')) return false;
    const auto slash = path.rfind('/');
    const auto owner = slash == 0 ? tree.root(from) : BarCatalog::resolveNodePath(tree, from, path.substr(0, slash));
    if (owner == Lattice::InvalidNodeId) return false;
    const auto id = nodes.exports.find(owner, path.substr(slash + 1));
    if (id == Lattice::InvalidExportId) return false;
    if (exports.kind(id) == Lattice::ExportKind::Action) return true;
    const auto current = exports.value(id);
    if (!current) return false;
    if (current->is<bool>()) return current->get<bool>();
    if (current->is<std::string>()) return !current->require<std::string>().empty();
    if (current->is<int64_t>()) return current->get<int64_t>() > 0;
    if (current->is<double>()) return current->get<double>() > 0.0;
    return true;
}

std::optional<NodeId> findCatalogWidget(const Lattice::TreeView& tree, Lattice::NodeSystem& nodes, NodeId wguiId,
                                        std::string_view implementationName) {
    const auto widgetApi = nodes.blueprints.find<TitleBarWidget>();
    if (widgetApi == Lattice::InvalidBlueprintId) return std::nullopt;
    for (const auto child : tree.children(wguiId)) {
        const auto info = tree.info(child);
        if (info.state != NodeState::Active || info.name != "catalog") continue;
        for (const auto member : tree.children(child)) {
            const auto memberInfo = tree.info(member);
            if (memberInfo.state != NodeState::Active) continue;
            if (!nodes.query.resolve(member, widgetApi)) continue;
            const auto implId = nodes.registry.require(member).implementation();
            if (nodes.blueprints.require(implId).name == implementationName) return member;
        }
    }
    return std::nullopt;
}

struct RankedItem {
    int64_t order = 0;
    int kindRank = 0;
    std::string sortKey;
    json item;
};

struct MenuNode {
    std::string name;
    int64_t order = 0;
    bool hasOrder = false;
    std::string label;
    std::string locale;
    std::string icon;
    std::string zone;
    std::map<std::string, std::unique_ptr<MenuNode>, std::less<>> submenus;
    std::vector<RankedItem> items;
};

json buildGroupJson(const std::string& idPrefix, const MenuNode& group, bool isCategory) {
    std::vector<RankedItem> combined = group.items;
    for (const auto& [name, sub] : group.submenus) {
        if (auto built = buildGroupJson(idPrefix + "/" + name, *sub, false); !built.is_null())
            combined.push_back({sub->order, 0, name, std::move(built)});
    }
    if (combined.empty()) return nullptr;
    std::ranges::stable_sort(combined, [](const RankedItem& a, const RankedItem& b) {
        return std::tie(a.order, a.kindRank, a.sortKey) < std::tie(b.order, b.kindRank, b.sortKey);
    });
    json items = json::array();
    for (auto& entry : combined) items.push_back(std::move(entry.item));
    json result{{"id", idPrefix},
                {"kind", isCategory ? "category" : "group"},
                {"label", group.label.empty() ? "menu." + group.name : group.label},
                {"locale", group.locale.empty() ? "wgui.shell" : group.locale},
                {"fallback", group.name},
                {"submenu", false},
                {"items", std::move(items)}};
    if (!group.icon.empty()) result["icon"] = group.icon;
    return result;
}

json projectAction(const std::string& itemId, const std::string& key, const json& fields, const Lattice::TreeView& tree,
                   Lattice::NodeSystem& nodes, const ExportsView& exports, NodeId wguiId) {
    const auto actionPath = textField(fields, "action");
    const auto actionId = resolveExport(tree, nodes, exports, wguiId, actionPath, Lattice::ExportKind::Action);
    if (actionId == Lattice::InvalidExportId) return nullptr;

    json args = json::array();
    if (const auto argsIt = fields.find("args"); argsIt != fields.end()) {
        if (!argsIt->is_array()) return nullptr;
        args = *argsIt;
    }
    const size_t argCount = args.size();
    if (argCount < exports.requiredArguments(actionId) || argCount > exports.argumentTypes(actionId).size())
        return nullptr;

    auto label = textField(fields, "label", key);
    if (label.empty()) label = key;
    json button{{"id", itemId},
                {"kind", "action"},
                {"export", actionId},
                {"label", std::move(label)},
                {"fallback", key},
                {"locale", textField(fields, "locale")},
                {"icon", textField(fields, "icon")}};
    if (const auto tone = textField(fields, "tone"); !tone.empty()) button["tone"] = tone;
    if (!args.empty()) button["args"] = std::move(args);
    if (const auto enabledBy = textField(fields, "enabledBy"); !enabledBy.empty()) {
        const auto flag = resolveExport(tree, nodes, exports, wguiId, enabledBy, Lattice::ExportKind::Param);
        button["enabledBy"] = flag == Lattice::InvalidExportId ? json(nullptr) : json(flag);
    }
    return button;
}

json projectChoice(const std::string& itemId, const std::string& key, const json& fields, const Lattice::TreeView& tree,
                   Lattice::NodeSystem& nodes, const ExportsView& exports, NodeId wguiId,
                   const BarCatalog::LinkDescription& describeLink) {
    const auto paramId =
        resolveExport(tree, nodes, exports, wguiId, textField(fields, "choice"), Lattice::ExportKind::Param);
    if (paramId == Lattice::InvalidExportId) return nullptr;
    json options = json::array();
    if (describeLink) {
        const auto link = describeLink(paramId);
        if (const auto through = link.find("through"); through != link.end() && through->contains("choices"))
            options = through->at("choices");
    }
    if (options.empty()) {
        const auto rules = exports.rules(paramId);
        if (!rules.choices.empty()) options = StdIo::toJson(Lattice::Value{rules.choices});
    }
    if (options.empty()) return nullptr;
    auto label = textField(fields, "label", key);
    if (label.empty()) label = key;
    return {{"id", itemId},
            {"export", paramId},
            {"kind", "choice"},
            {"label", std::move(label)},
            {"locale", textField(fields, "locale")},
            {"choices", std::move(options)}};
}

json projectToggle(const std::string& itemId, const std::string& key, const json& fields, const Lattice::TreeView& tree,
                   Lattice::NodeSystem& nodes, const ExportsView& exports, NodeId wguiId) {
    const auto paramId =
        resolveExport(tree, nodes, exports, wguiId, textField(fields, "toggle"), Lattice::ExportKind::Param);
    if (paramId == Lattice::InvalidExportId) return nullptr;
    const auto current = exports.value(paramId);
    if (!current || !current->is<bool>()) return nullptr;
    auto label = textField(fields, "label", key);
    if (label.empty()) label = key;
    return {{"id", itemId},
            {"export", paramId},
            {"kind", "toggle"},
            {"label", std::move(label)},
            {"locale", textField(fields, "locale")}};
}

std::vector<std::pair<std::string, json>> projectToggles(const std::string& key, const json& fields,
                                                         const Lattice::TreeView& tree, Lattice::NodeSystem& nodes,
                                                         const ExportsView& exports, NodeId wguiId) {
    const auto source = BarCatalog::resolveNodePath(tree, wguiId, textField(fields, "toggles"));
    if (source == Lattice::InvalidNodeId) return {};
    const auto locale = textField(fields, "locale");
    std::vector<std::pair<std::string, json>> result;
    for (const auto id : nodes.exports.owned(source)) {
        const auto* entry = nodes.exports.get(id);
        if (!entry || entry->kind != Lattice::ExportKind::Param) continue;
        const auto val = exports.value(id);
        if (!val || !val->is<bool>() || !exports.rules(id).choices.empty()) continue;
        result.emplace_back(entry->name, json{{"id", std::format("toggle:{}:{}", key, entry->name)},
                                              {"export", id},
                                              {"kind", "toggle"},
                                              {"label", entry->name},
                                              {"locale", locale}});
    }
    std::ranges::sort(result, {}, [](const auto& item) { return item.first; });
    return result;
}

json projectPanelsMenu(const std::string& itemId, const std::string& key, const json& fields,
                       Lattice::NodeSystem& nodes, NodeId wguiId, const json& panelViews) {
    if (!panelViews.is_array()) return nullptr;
    const auto show = nodes.exports.find(wguiId, "show_panel");
    const auto add = nodes.exports.find(wguiId, "open_panel");
    if (show == Lattice::InvalidExportId || add == Lattice::InvalidExportId) return nullptr;

    std::string group = "workspace";
    if (const auto it = fields.find("panels"); it != fields.end() && it->is_string() && !it->get<std::string>().empty())
        group = it->get<std::string>();

    auto items = json::array();
    std::unordered_set<std::string> kinds;
    for (const auto& view : panelViews) {
        const auto kind = view.value("kind", std::string{});
        if (kind.empty() || !kinds.insert(kind).second) continue;
        const auto provider = view.at("name").get<std::string>();
        const auto sep = provider.find("::");
        const auto locale = sep == std::string::npos ? std::string{} : provider.substr(0, sep) + ".titlebar";
        const auto args = json::array({kind, group});
        items.push_back({{"id", std::format("{}:{}", itemId, kind)},
                         {"kind", "action"},
                         {"label", kind},
                         {"locale", locale},
                         {"export", show},
                         {"args", args},
                         {"passWindow", true},
                         {"add", {{"export", add}, {"args", args}, {"passWindow", true}}}});
    }
    if (items.empty()) return nullptr;
    auto label = textField(fields, "label");
    if (label.empty()) label = "menu." + key;
    return {{"id", itemId},
            {"kind", "group"},
            {"label", std::move(label)},
            {"locale", textField(fields, "locale", "wgui.shell")},
            {"fallback", key},
            {"submenu", true},
            {"items", std::move(items)}};
}

}

BarCatalog::BarCatalog(IOSubsystem& io, std::vector<std::filesystem::path> roots)
    : io_(io), appRoot_(std::filesystem::current_path()) {
    for (auto& folder : roots) explicitRoots_.push_back({std::move(folder)});
    reload();
}

std::vector<BarCatalog::Root> BarCatalog::activeRoots() const {
    if (!explicitRoots_.empty()) return explicitRoots_;
    std::vector<Root> roots;
    std::error_code error;
    std::vector<std::filesystem::path> packages;
    if (const auto dir = appRoot_ / "packages"; std::filesystem::is_directory(dir, error)) {
        for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
            if (!entry.is_directory(error)) continue;
            if (const auto bars = entry.path() / "config" / "wgui" / "bars"; std::filesystem::is_directory(bars, error))
                packages.push_back(bars);
        }
    }
    std::ranges::sort(packages);
    for (auto& folder : packages) roots.push_back({std::move(folder)});
    roots.push_back({appRoot_ / "config" / "wgui" / "bars"});
    roots.push_back({appRoot_ / "user" / "config" / "wgui" / "bars"});
    return roots;
}

std::vector<BarCatalog::FileEntry> BarCatalog::scan() const {
    std::vector<FileEntry> entries;
    const auto roots = activeRoots();
    for (size_t rootIndex = 0; rootIndex < roots.size(); ++rootIndex) {
        const auto& root = roots[rootIndex];
        std::error_code error;
        if (!std::filesystem::is_directory(root.folder, error)) continue;
        const auto options = std::filesystem::directory_options::follow_directory_symlink |
                             std::filesystem::directory_options::skip_permission_denied;
        for (const auto& item : std::filesystem::recursive_directory_iterator(root.folder, options, error)) {
            if (!item.is_regular_file(error)) continue;
            const auto& file = item.path();
            if (!supportedExtension(file)) continue;
            const auto depth = pathDepth(file.lexically_relative(root.folder));
            const auto size = item.file_size(error);
            const auto mtime = item.last_write_time(error).time_since_epoch().count();
            entries.push_back({file, rootIndex, depth, size, mtime});
        }
    }
    std::ranges::sort(entries, [](const FileEntry& left, const FileEntry& right) {
        return std::tie(left.rootIndex, left.depth, left.file) < std::tie(right.rootIndex, right.depth, right.file);
    });
    return entries;
}

void BarCatalog::loadFiles(const std::vector<FileEntry>& entries) {
    CatalogMap next;
    for (const auto& entry : entries) {
        try {
            const auto document = io_.read(entry.file);
            const auto jsonDoc = StdIo::toJson(Lattice::Value(document.root()));
            if (!jsonDoc.is_object()) continue;
            for (const auto scopeName : {"window", "panel", "group"}) {
                const auto scopeIt = jsonDoc.find(scopeName);
                if (scopeIt == jsonDoc.end() || !scopeIt->is_object()) continue;
                auto& scopeMap = next[scopeName];
                for (const auto& [targetName, itemsObj] : scopeIt->items()) {
                    if (!itemsObj.is_object()) continue;
                    auto& targetMap = scopeMap[targetName];
                    for (const auto& [itemId, itemFields] : itemsObj.items()) {
                        if (!itemFields.is_object()) continue;
                        auto& merged = targetMap[itemId];
                        if (!merged.is_object()) merged = json::object();
                        for (const auto& [fieldKey, fieldVal] : itemFields.items()) merged[fieldKey] = fieldVal;
                    }
                }
            }
        } catch (const std::exception& error) {
            Logger::warning("Wgui", "Bar config '{}' skipped: {}", entry.file.generic_string(), error.what());
        }
    }
    catalog_ = std::move(next);
}

bool BarCatalog::poll() {
    const auto entries = scan();
    const bool changed = entries != lastFiles_;
    if (loaded_ && !changed) return false;
    loadFiles(entries);
    lastFiles_ = entries;
    loaded_ = true;
    return changed;
}

void BarCatalog::reload() {
    const auto entries = scan();
    loadFiles(entries);
    lastFiles_ = entries;
    loaded_ = true;
}

bool BarCatalog::hasWindow(std::string_view name) const {
    const auto scopeIt = catalog_.find("window");
    if (scopeIt == catalog_.end()) return false;
    return scopeIt->second.contains(name);
}

Lattice::NodeId BarCatalog::resolveNodePath(const Lattice::TreeView& tree, Lattice::NodeId from,
                                            std::string_view path) {
    if (!path.starts_with('/')) return Lattice::InvalidNodeId;
    auto node = tree.root(from);
    while (true) {
        path.remove_prefix(1);
        const auto separator = path.find('/');
        const auto segment = path.substr(0, separator);
        const auto children = tree.children(node);
        const auto found = std::ranges::find_if(children, [&](auto child) {
            return tree.label(child) == segment && tree.info(child).state == NodeState::Active;
        });
        if (found == children.end()) return Lattice::InvalidNodeId;
        node = *found;
        if (separator == std::string_view::npos) return node;
        path.remove_prefix(separator);
    }
}

json BarCatalog::project(Lattice::NodeSystem& nodes, NodeId wguiId, std::string_view scope, std::string_view target,
                         const json& panelViews, const LinkDescription& describeLink) const {
    const auto scopeIt = catalog_.find(scope);
    if (scopeIt == catalog_.end()) return nullptr;
    const auto targetIt = scopeIt->second.find(target);
    if (targetIt == scopeIt->second.end()) return nullptr;

    const Lattice::TreeView tree{nodes};
    const ExportsView exports{nodes};
    const auto defaultItemZone = scope == "window" ? std::string_view{"center"} : std::string_view{"right"};
    const auto defaultCategoryZone = scope == "window" ? std::string_view{"left"} : std::string_view{"right"};

    std::array<std::pair<std::string_view, std::vector<RankedItem>>, 3> zoneBuckets{
        {{"left", {}}, {"center", {}}, {"right", {}}}};
    const auto bucketOf = [&](std::string_view zoneName) -> std::vector<RankedItem>* {
        for (auto& [name, vec] : zoneBuckets)
            if (name == zoneName) return &vec;
        return nullptr;
    };

    std::map<std::string, std::unique_ptr<MenuNode>, std::less<>> topMenus;
    const auto ensureMenuChain = [&](const std::vector<std::string>& parts) -> MenuNode* {
        if (parts.empty()) return nullptr;
        auto& top = topMenus[parts.front()];
        if (!top) top = std::make_unique<MenuNode>(MenuNode{.name = parts.front()});
        MenuNode* current = top.get();
        for (size_t i = 1; i < parts.size(); ++i) {
            auto& child = current->submenus[parts[i]];
            if (!child) child = std::make_unique<MenuNode>(MenuNode{.name = parts[i]});
            current = child.get();
        }
        return current;
    };

    for (const auto& [itemKey, fields] : targetIt->second) {
        if (!boolField(fields, "enabled", true)) continue;
        if (!conditionMet(tree, nodes, exports, wguiId, textField(fields, "when"))) continue;

        const auto kind = textField(fields, "kind");
        const auto menuPath = splitMenuPath(textField(fields, "menu"));
        const auto order = intField(fields, "order", 0);
        auto zone = textField(fields, "zone");

        if (kind == "menu") {
            std::vector<std::string> fullPath = menuPath;
            fullPath.push_back(itemKey);
            if (auto* menu = ensureMenuChain(fullPath)) {
                menu->order = order;
                menu->hasOrder = true;
                if (const auto label = textField(fields, "label"); !label.empty()) menu->label = label;
                if (const auto locale = textField(fields, "locale"); !locale.empty()) menu->locale = locale;
                if (const auto icon = textField(fields, "icon"); !icon.empty()) menu->icon = icon;
                if (!zone.empty() && bucketOf(zone)) menu->zone = zone;
            }
            continue;
        }

        if (zone.empty()) zone = std::string(menuPath.empty() ? defaultItemZone : defaultCategoryZone);
        const std::string itemId = std::format("{}:{}:{}", scope, target, itemKey);

        std::vector<RankedItem> produced;
        if (fields.contains("action")) {
            if (auto btn = projectAction(itemId, itemKey, fields, tree, nodes, exports, wguiId); !btn.is_null())
                produced.push_back({order, 1, itemKey, std::move(btn)});
        } else if (fields.contains("choice")) {
            if (auto item = projectChoice(itemId, itemKey, fields, tree, nodes, exports, wguiId, describeLink);
                !item.is_null())
                produced.push_back({order, 1, itemKey, std::move(item)});
        } else if (fields.contains("toggle")) {
            if (auto item = projectToggle(itemId, itemKey, fields, tree, nodes, exports, wguiId); !item.is_null())
                produced.push_back({order, 1, itemKey, std::move(item)});
        } else if (fields.contains("toggles")) {
            for (auto& [paramName, item] : projectToggles(itemKey, fields, tree, nodes, exports, wguiId))
                produced.push_back({order, 1, std::format("{}:{}", itemKey, paramName), std::move(item)});
        } else if (fields.contains("panels")) {
            if (auto sub = projectPanelsMenu(itemId, itemKey, fields, nodes, wguiId, panelViews); !sub.is_null())
                produced.push_back({order, 0, itemKey, std::move(sub)});
        } else if (const auto widgetImpl = textField(fields, "widget"); !widgetImpl.empty()) {
            if (const auto widgetId = findCatalogWidget(tree, nodes, wguiId, widgetImpl)) {
                const auto* widget = static_cast<const TitleBarWidget*>(
                    nodes.query.resolve(*widgetId, nodes.blueprints.find<TitleBarWidget>()));
                if (widget) {
                    produced.push_back({order,
                                        2,
                                        itemKey,
                                        {{"id", *widgetId},
                                         {"kind", "widget"},
                                         {"implementation", widgetImpl},
                                         {"web", widget->web},
                                         {"widgetKind", widget->kind}}});
                }
            }
        }

        if (produced.empty()) continue;
        if (!menuPath.empty()) {
            if (auto* parent = ensureMenuChain(menuPath)) {
                for (auto& entry : produced) parent->items.push_back(std::move(entry));
            }
            continue;
        }
        if (auto* bucket = bucketOf(zone)) {
            for (auto& entry : produced) bucket->push_back(std::move(entry));
        }
    }

    for (const auto& [name, menu] : topMenus) {
        const std::string catId = std::format("{}:{}:menu:{}", scope, target, name);
        auto built = buildGroupJson(catId, *menu, true);
        if (built.is_null()) continue;
        const std::string zone = !menu->zone.empty() ? menu->zone : std::string(defaultCategoryZone);
        if (auto* bucket = bucketOf(zone)) bucket->push_back({menu->order, 0, name, std::move(built)});
    }

    json zones = json::object();
    json categories = json::array();
    json actions = json::array();
    json widgets = json::array();
    bool hasAny = false;

    for (auto& [zoneName, vec] : zoneBuckets) {
        std::ranges::stable_sort(vec, [](const RankedItem& a, const RankedItem& b) {
            return std::tie(a.order, a.kindRank, a.sortKey) < std::tie(b.order, b.kindRank, b.sortKey);
        });
        json list = json::array();
        for (auto& entry : vec) {
            hasAny = true;
            const auto kind = entry.item.value("kind", std::string{});
            if (kind == "category") {
                auto cat = entry.item;
                cat["kind"] = "group";
                categories.push_back(std::move(cat));
            } else if (kind == "action") {
                actions.push_back(entry.item);
            } else if (kind == "widget") {
                widgets.push_back({{"id", entry.item.at("id")},
                                   {"implementation", entry.item.at("implementation")},
                                   {"web", entry.item.at("web")},
                                   {"kind", entry.item.at("widgetKind")}});
            }
            list.push_back(std::move(entry.item));
        }
        zones[std::string(zoneName)] = std::move(list);
    }

    if (!hasAny) return nullptr;
    return {{"zones", std::move(zones)},
            {"categories", std::move(categories)},
            {"actions", std::move(actions)},
            {"widgets", std::move(widgets)}};
}

json BarCatalog::projectPanels(Lattice::NodeSystem& nodes, NodeId wguiId, const json& panelViews,
                               const LinkDescription& describeLink) const {
    json result = json::object();
    const auto scopeIt = catalog_.find("panel");
    if (scopeIt == catalog_.end()) return result;
    for (const auto& [kind, _] : scopeIt->second) {
        if (auto bar = project(nodes, wguiId, "panel", kind, panelViews, describeLink); !bar.is_null())
            result[kind] = std::move(bar);
    }
    return result;
}

}
