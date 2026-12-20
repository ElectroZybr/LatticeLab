#include "BarCatalog.hpp"
#include "LayeredFiles.hpp"
#include "platform/Platform.hpp"

#include <Lattice/kernel/ExportsView.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <json/ValueJson.hpp>
#include <lattice-messages/Messages.hpp>
#include <lattice-tools/Document.hpp>
#include <memory>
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

Lattice::ExportId findExport(const Lattice::ExportsView& exports, NodeId owner, std::string_view name) {
    for (const auto id : exports.owned(owner))
        if (exports.name(id) == name) return id;
    return Lattice::InvalidExportId;
}

Lattice::ExportId resolveExport(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, NodeId from,
                                std::string_view path, Lattice::ExportKind kind) {
    if (!path.starts_with('/')) return Lattice::InvalidExportId;
    const auto slash = path.rfind('/');
    const auto owner = slash == 0 ? tree.root(from) : BarCatalog::resolveNodePath(tree, from, path.substr(0, slash));
    if (owner == Lattice::InvalidNodeId) return Lattice::InvalidExportId;
    const auto id = findExport(exports, owner, path.substr(slash + 1));
    return exports.kind(id) == kind ? id : Lattice::InvalidExportId;
}

bool conditionMet(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, NodeId from,
                  std::string_view path) {
    if (path.empty()) return true;
    if (BarCatalog::resolveNodePath(tree, from, path) != Lattice::InvalidNodeId) return true;
    if (!path.starts_with('/')) return false;
    const auto slash = path.rfind('/');
    const auto owner = slash == 0 ? tree.root(from) : BarCatalog::resolveNodePath(tree, from, path.substr(0, slash));
    if (owner == Lattice::InvalidNodeId) return false;
    const auto id = findExport(exports, owner, path.substr(slash + 1));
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

struct WidgetInfo {
    NodeId id = Lattice::InvalidNodeId;
    std::string web;
    std::string kind;
};

std::optional<WidgetInfo> findCatalogWidget(const Lattice::TreeView& tree, const Lattice::ExportsView& exports,
                                            NodeId wguiId, std::string_view implementationName) {
    for (const auto child : tree.children(wguiId)) {
        const auto info = tree.info(child);
        if (info.state != NodeState::Active || info.name != "catalog") continue;
        for (const auto member : tree.children(child)) {
            const auto memberInfo = tree.info(member);
            if (memberInfo.state != NodeState::Active) continue;
            if (memberInfo.name != implementationName && memberInfo.implementation != implementationName) continue;
            if (memberInfo.type != "TitleBarWidget" && !memberInfo.type.ends_with("::TitleBarWidget")) continue;
            const auto webId = findExport(exports, member, "web");
            const auto kindId = findExport(exports, member, "kind");
            const auto webVal = webId != Lattice::InvalidExportId ? exports.value(webId) : std::nullopt;
            const auto kindVal = kindId != Lattice::InvalidExportId ? exports.value(kindId) : std::nullopt;
            if (webVal && webVal->is<std::string>() && kindVal && kindVal->is<std::string>())
                return WidgetInfo{member, webVal->require<std::string>(), kindVal->require<std::string>()};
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

void attachBind(json& obj, const json& fields) {
    if (const auto bind = textField(fields, "bind"); !bind.empty()) obj["bind"] = bind;
}

MenuNode* ensureMenuChain(std::map<std::string, std::unique_ptr<MenuNode>, std::less<>>& topMenus,
                          const std::vector<std::string>& parts) {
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
}

void applyMenuFields(MenuNode& menu, const json& fields, int64_t order) {
    menu.order = order;
    menu.hasOrder = true;
    if (const auto label = textField(fields, "label"); !label.empty()) menu.label = label;
    if (const auto locale = textField(fields, "locale"); !locale.empty()) menu.locale = locale;
    if (const auto icon = textField(fields, "icon"); !icon.empty()) menu.icon = icon;
}

json buildGroupJson(const std::string& idPrefix, const MenuNode& group, bool isCategory, bool asSubmenu = false) {
    std::vector<RankedItem> combined = group.items;
    for (const auto& [name, sub] : group.submenus) {
        if (auto built = buildGroupJson(idPrefix + "/" + name, *sub, false, asSubmenu); !built.is_null())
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
                {"submenu", asSubmenu},
                {"items", std::move(items)}};
    if (!group.icon.empty()) result["icon"] = group.icon;
    return result;
}

json projectAction(const std::string& itemId, const std::string& key, const json& fields, const Lattice::TreeView& tree,
                   const Lattice::ExportsView& exports, NodeId wguiId) {
    const auto actionPath = textField(fields, "action");
    const auto actionId = resolveExport(tree, exports, wguiId, actionPath, Lattice::ExportKind::Action);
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
    attachBind(button, fields);
    if (!args.empty()) button["args"] = std::move(args);
    if (const auto enabledBy = textField(fields, "enabledBy"); !enabledBy.empty()) {
        const auto flag = resolveExport(tree, exports, wguiId, enabledBy, Lattice::ExportKind::Param);
        button["enabledBy"] = flag == Lattice::InvalidExportId ? json(nullptr) : json(flag);
    }
    return button;
}

json projectCommand(const std::string& itemId, const std::string& key, const json& fields) {
    const auto command = textField(fields, "command");
    if (command.empty()) return nullptr;

    json args = json::array();
    if (const auto argsIt = fields.find("args"); argsIt != fields.end()) {
        if (!argsIt->is_array()) return nullptr;
        args = *argsIt;
    }

    auto label = textField(fields, "label", key);
    if (label.empty()) label = key;
    json item{{"id", itemId},       {"kind", "command"},
              {"command", command}, {"label", std::move(label)},
              {"fallback", key},    {"locale", textField(fields, "locale")}};
    if (const auto icon = textField(fields, "icon"); !icon.empty()) item["icon"] = icon;
    if (const auto tone = textField(fields, "tone"); !tone.empty()) item["tone"] = tone;
    attachBind(item, fields);
    if (!args.empty()) item["args"] = std::move(args);
    return item;
}

json projectChoice(const std::string& itemId, const std::string& key, const json& fields, const Lattice::TreeView& tree,
                   const Lattice::ExportsView& exports, NodeId wguiId,
                   const BarCatalog::LinkDescription& describeLink) {
    const auto paramId = resolveExport(tree, exports, wguiId, textField(fields, "choice"), Lattice::ExportKind::Param);
    if (paramId == Lattice::InvalidExportId) return nullptr;
    json options = json::array();
    if (describeLink) {
        const auto link = describeLink(paramId);
        if (const auto through = link.find("through"); through != link.end() && through->contains("choices"))
            options = through->at("choices");
    }
    if (options.empty()) {
        const auto rules = exports.rules(paramId);
        if (!rules.choices.empty()) options = Json::toJson(Lattice::Value{rules.choices});
    }
    if (options.empty()) return nullptr;
    auto label = textField(fields, "label", key);
    if (label.empty()) label = key;
    json item{{"id", itemId},
              {"export", paramId},
              {"kind", "choice"},
              {"label", std::move(label)},
              {"locale", textField(fields, "locale")},
              {"choices", std::move(options)}};
    attachBind(item, fields);
    return item;
}

json projectToggle(const std::string& itemId, const std::string& key, const json& fields, const Lattice::TreeView& tree,
                   const Lattice::ExportsView& exports, NodeId wguiId) {
    const auto paramId = resolveExport(tree, exports, wguiId, textField(fields, "toggle"), Lattice::ExportKind::Param);
    if (paramId == Lattice::InvalidExportId) return nullptr;
    const auto current = exports.value(paramId);
    if (!current || !current->is<bool>()) return nullptr;
    auto label = textField(fields, "label", key);
    if (label.empty()) label = key;
    json item{{"id", itemId},
              {"export", paramId},
              {"kind", "toggle"},
              {"label", std::move(label)},
              {"locale", textField(fields, "locale")}};
    attachBind(item, fields);
    return item;
}

std::vector<std::pair<std::string, json>> projectToggles(const std::string& key, const json& fields,
                                                         const Lattice::TreeView& tree,
                                                         const Lattice::ExportsView& exports, NodeId wguiId) {
    const auto source = BarCatalog::resolveNodePath(tree, wguiId, textField(fields, "toggles"));
    if (source == Lattice::InvalidNodeId) return {};
    const auto locale = textField(fields, "locale");
    std::vector<std::pair<std::string, json>> result;
    for (const auto id : exports.owned(source)) {
        if (exports.kind(id) != Lattice::ExportKind::Param) continue;
        const auto val = exports.value(id);
        if (!val || !val->is<bool>() || !exports.rules(id).choices.empty()) continue;
        const std::string paramName{exports.name(id)};
        result.emplace_back(paramName, json{{"id", std::format("toggle:{}:{}", key, paramName)},
                                            {"export", id},
                                            {"kind", "toggle"},
                                            {"label", paramName},
                                            {"locale", locale}});
    }
    std::ranges::sort(result, {}, [](const auto& item) { return item.first; });
    return result;
}

json projectPanelsMenu(const std::string& itemId, const std::string& key, const json& fields,
                       const Lattice::ExportsView& exports, NodeId wguiId, const json& panelViews) {
    if (!panelViews.is_array()) return nullptr;
    const auto show = findExport(exports, wguiId, "show_panel");
    const auto add = findExport(exports, wguiId, "open_panel");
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

std::vector<RankedItem> projectEntryItems(std::string_view scope, std::string_view target, const std::string& itemKey,
                                          const json& fields, int64_t order, const Lattice::TreeView& tree,
                                          const Lattice::ExportsView& exports, NodeId wguiId, const json& panelViews,
                                          const BarCatalog::LinkDescription& describeLink, bool allowWidgets) {
    const std::string itemId = std::format("{}:{}:{}", scope, target, itemKey);
    const auto kind = textField(fields, "kind");
    std::vector<RankedItem> produced;
    if (kind == "separator" || boolField(fields, "separator", false)) {
        produced.push_back({order, 1, itemKey, {{"id", itemId}, {"kind", "separator"}}});
    } else if (fields.contains("command")) {
        if (auto cmd = projectCommand(itemId, itemKey, fields); !cmd.is_null())
            produced.push_back({order, 1, itemKey, std::move(cmd)});
    } else if (fields.contains("action")) {
        if (auto btn = projectAction(itemId, itemKey, fields, tree, exports, wguiId); !btn.is_null())
            produced.push_back({order, 1, itemKey, std::move(btn)});
    } else if (fields.contains("choice")) {
        if (auto item = projectChoice(itemId, itemKey, fields, tree, exports, wguiId, describeLink); !item.is_null())
            produced.push_back({order, 1, itemKey, std::move(item)});
    } else if (fields.contains("toggle")) {
        if (auto item = projectToggle(itemId, itemKey, fields, tree, exports, wguiId); !item.is_null())
            produced.push_back({order, 1, itemKey, std::move(item)});
    } else if (fields.contains("toggles")) {
        for (auto& [paramName, item] : projectToggles(itemKey, fields, tree, exports, wguiId))
            produced.push_back({order, 1, std::format("{}:{}", itemKey, paramName), std::move(item)});
    } else if (fields.contains("panels")) {
        if (auto sub = projectPanelsMenu(itemId, itemKey, fields, exports, wguiId, panelViews); !sub.is_null())
            produced.push_back({order, 0, itemKey, std::move(sub)});
    } else if (allowWidgets) {
        if (const auto widgetImpl = textField(fields, "widget"); !widgetImpl.empty()) {
            if (const auto widget = findCatalogWidget(tree, exports, wguiId, widgetImpl)) {
                produced.push_back({order,
                                    2,
                                    itemKey,
                                    {{"id", widget->id},
                                     {"kind", "widget"},
                                     {"implementation", widgetImpl},
                                     {"web", widget->web},
                                     {"widgetKind", widget->kind}}});
            }
        }
    }
    return produced;
}

}

BarCatalog::BarCatalog(Lattice::DocumentIO& io, std::vector<std::filesystem::path> roots)
    : io_(io), appRoot_(Platform::applicationDirectory()) {
    for (auto& folder : roots) explicitRoots_.push_back({std::move(folder)});
    reload();
}

std::vector<BarCatalog::Root> BarCatalog::activeRoots() const {
    if (!explicitRoots_.empty()) return explicitRoots_;
    std::vector<Root> roots;
    for (auto& entry : Layered::collectRoots(appRoot_, std::filesystem::path("wgui") / "bars"))
        roots.push_back({std::move(entry.folder)});
    return roots;
}

std::vector<BarCatalog::FileEntry> BarCatalog::scan() const {
    std::vector<Layered::Root> roots;
    for (const auto& root : activeRoots()) roots.push_back({root.folder, {}});
    std::vector<FileEntry> entries;
    for (auto& scanned : Layered::scan(roots, [this](const std::filesystem::path& file) { return io_.supports(file); }))
        entries.push_back({std::move(scanned.file), scanned.rootIndex, scanned.depth, scanned.size, scanned.mtime});
    return entries;
}

void BarCatalog::loadFiles(const std::vector<FileEntry>& entries) {
    CatalogMap next;
    for (const auto& entry : entries) {
        try {
            const auto document = io_.read(entry.file);
            const auto jsonDoc = Json::toJson(Lattice::Value(document.root()));
            if (!jsonDoc.is_object()) continue;
            for (const auto scopeName : {"window", "panel", "group", "context"}) {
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
            Lattice::Message::warning("Wgui", "Bar config '{}' skipped: {}", entry.file.generic_string(), error.what());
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
        Lattice::NodeId next = Lattice::InvalidNodeId;
        for (const auto child : children) {
            if (tree.info(child).state == NodeState::Active && tree.label(child) == segment) {
                next = child;
                break;
            }
        }
        if (next == Lattice::InvalidNodeId) {
            size_t matches = 0;
            for (const auto child : children) {
                if (tree.info(child).state == NodeState::Active && tree.name(child) == segment) {
                    next = child;
                    ++matches;
                }
            }
            if (matches != 1) return Lattice::InvalidNodeId;
        }
        node = next;
        if (separator == std::string_view::npos) return node;
        path.remove_prefix(separator);
    }
}

json BarCatalog::project(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, NodeId wguiId,
                         std::string_view scope, std::string_view target, const json& panelViews,
                         const LinkDescription& describeLink) const {
    const auto scopeIt = catalog_.find(scope);
    if (scopeIt == catalog_.end()) return nullptr;
    const auto targetIt = scopeIt->second.find(target);
    if (targetIt == scopeIt->second.end()) return nullptr;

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

    for (const auto& [itemKey, fields] : targetIt->second) {
        if (!boolField(fields, "enabled", true)) continue;
        if (!conditionMet(tree, exports, wguiId, textField(fields, "when"))) continue;

        const auto kind = textField(fields, "kind");
        const auto menuPath = splitMenuPath(textField(fields, "menu"));
        const auto order = intField(fields, "order", 0);
        auto zone = textField(fields, "zone");

        if (kind == "menu") {
            std::vector<std::string> fullPath = menuPath;
            fullPath.push_back(itemKey);
            if (auto* menu = ensureMenuChain(topMenus, fullPath)) {
                applyMenuFields(*menu, fields, order);
                if (!zone.empty() && bucketOf(zone)) menu->zone = zone;
            }
            continue;
        }

        if (zone.empty()) zone = std::string(menuPath.empty() ? defaultItemZone : defaultCategoryZone);
        auto produced = projectEntryItems(scope, target, itemKey, fields, order, tree, exports, wguiId, panelViews,
                                          describeLink, true);
        if (produced.empty()) continue;
        if (!menuPath.empty()) {
            if (auto* parent = ensureMenuChain(topMenus, menuPath)) {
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
    bool hasAny = false;

    for (auto& [zoneName, vec] : zoneBuckets) {
        std::ranges::stable_sort(vec, [](const RankedItem& a, const RankedItem& b) {
            return std::tie(a.order, a.kindRank, a.sortKey) < std::tie(b.order, b.kindRank, b.sortKey);
        });
        json list = json::array();
        for (auto& entry : vec) {
            hasAny = true;
            list.push_back(std::move(entry.item));
        }
        zones[std::string(zoneName)] = std::move(list);
    }

    if (!hasAny) return nullptr;
    return {{"zones", std::move(zones)}};
}

json BarCatalog::projectPanels(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, NodeId wguiId,
                               const json& panelViews, const LinkDescription& describeLink) const {
    json result = json::object();
    const auto scopeIt = catalog_.find("panel");
    if (scopeIt == catalog_.end()) return result;
    for (const auto& [kind, _] : scopeIt->second) {
        if (auto bar = project(tree, exports, wguiId, "panel", kind, panelViews, describeLink); !bar.is_null())
            result[kind] = std::move(bar);
    }
    return result;
}

json BarCatalog::projectContext(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, NodeId wguiId,
                                std::string_view target, const json& panelViews,
                                const LinkDescription& describeLink) const {
    const auto scopeIt = catalog_.find("context");
    if (scopeIt == catalog_.end()) return nullptr;
    const auto targetIt = scopeIt->second.find(target);
    if (targetIt == scopeIt->second.end()) return nullptr;

    std::vector<RankedItem> rootItems;
    std::map<std::string, std::unique_ptr<MenuNode>, std::less<>> topMenus;

    for (const auto& [itemKey, fields] : targetIt->second) {
        if (!boolField(fields, "enabled", true)) continue;
        if (!conditionMet(tree, exports, wguiId, textField(fields, "when"))) continue;

        const auto kind = textField(fields, "kind");
        const auto menuPath = splitMenuPath(textField(fields, "menu"));
        const auto order = intField(fields, "order", 0);

        if (kind == "menu") {
            std::vector<std::string> fullPath = menuPath;
            fullPath.push_back(itemKey);
            if (auto* menu = ensureMenuChain(topMenus, fullPath)) applyMenuFields(*menu, fields, order);
            continue;
        }

        auto produced = projectEntryItems("context", target, itemKey, fields, order, tree, exports, wguiId, panelViews,
                                          describeLink, false);
        if (produced.empty()) continue;
        if (!menuPath.empty()) {
            if (auto* parent = ensureMenuChain(topMenus, menuPath)) {
                for (auto& entry : produced) parent->items.push_back(std::move(entry));
            }
            continue;
        }
        for (auto& entry : produced) rootItems.push_back(std::move(entry));
    }

    for (const auto& [name, menu] : topMenus) {
        const std::string catId = std::format("context:{}:menu:{}", target, name);
        if (auto built = buildGroupJson(catId, *menu, false, true); !built.is_null())
            rootItems.push_back({menu->order, 0, name, std::move(built)});
    }

    std::ranges::stable_sort(rootItems, [](const RankedItem& a, const RankedItem& b) {
        return std::tie(a.order, a.kindRank, a.sortKey) < std::tie(b.order, b.kindRank, b.sortKey);
    });

    json result = json::array();
    for (auto& entry : rootItems) result.push_back(std::move(entry.item));
    return result.empty() ? json(nullptr) : result;
}

json BarCatalog::projectContexts(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, NodeId wguiId,
                                 const json& panelViews, const LinkDescription& describeLink) const {
    json result = json::object();
    const auto scopeIt = catalog_.find("context");
    if (scopeIt == catalog_.end()) return result;
    for (const auto& [target, _] : scopeIt->second) {
        if (auto menu = projectContext(tree, exports, wguiId, target, panelViews, describeLink); !menu.is_null())
            result[target] = std::move(menu);
    }
    return result;
}

}
