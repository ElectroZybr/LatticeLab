#include "TitleBarMenu.hpp"

#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <stdio/Json.hpp>

#include <format>
#include <unordered_set>

namespace Wgui {
namespace {
using Lattice::NodeId;
using Lattice::NodeState;
using nlohmann::json;

json menuGroup(NodeId node, const std::string& name, json items, bool submenu = false) {
    if (items.empty()) return nullptr;
    return {{"id", node},       {"kind", "group"},    {"label", "menu." + name},  {"locale", "wgui.shell"},
            {"fallback", name}, {"submenu", submenu}, {"items", std::move(items)}};
}

class MenuProjection {
public:
    MenuProjection(Lattice::NodeSystem& nodes, const TitleBarLinkDescription& describeLink, const json& panelViews)
        : nodes_(nodes), tree_(nodes), exports_(nodes), describeLink_(describeLink), panelViews_(panelViews) {}

    json categories(NodeId bar) const;
    json actions(NodeId bar) const;

private:
    Lattice::NodeSystem& nodes_;
    Lattice::TreeView tree_;
    ExportsView exports_;
    const TitleBarLinkDescription& describeLink_;
    const json& panelViews_;

    json value(NodeId owner, std::string_view name) const {
        if (const auto data = exports_.value(nodes_.exports.find(owner, name))) return StdIo::toJson(*data);
        return nullptr;
    }

    std::string text(NodeId owner, std::string_view name) const {
        if (const auto data = exports_.value(nodes_.exports.find(owner, name)); data && data->is<std::string>())
            return data->require<std::string>();
        return {};
    }

    json section(NodeId node, const std::string& name) const;
    json actionButton(NodeId node, const std::string& name) const;
    json linkedParameter(NodeId node, bool toggle, const std::string& defaultLocale = {}) const;
    json panelMenu(NodeId node, const std::string& name) const;
    Lattice::ExportId target(NodeId from, std::string_view path, Lattice::ExportKind kind) const;
};

json MenuProjection::linkedParameter(NodeId node, bool toggle, const std::string& defaultLocale) const {
    const auto id = nodes_.exports.find(node, "value");
    const auto link = describeLink_(id);
    const auto through = link.find("through");
    if (through == link.end() || through->at("state") != "ready") return nullptr;
    auto label = text(node, "label");
    if (label.empty()) label = tree_.info(node).name;
    auto locale = text(node, "locale");
    if (locale.empty()) locale = defaultLocale;
    json result{{"id", node},
                {"export", id},
                {"kind", toggle ? "toggle" : "choice"},
                {"label", std::move(label)},
                {"locale", std::move(locale)}};
    if (!toggle) {
        const auto options = through->find("choices");
        if (options == through->end() || options->empty()) return nullptr;
        result["choices"] = *options;
    }
    return result;
}

json MenuProjection::panelMenu(NodeId node, const std::string& name) const {
    if (!panelViews_.is_array()) return nullptr;
    const auto show = nodes_.exports.find(node, "show");
    const auto add = nodes_.exports.find(node, "add");
    if (!nodes_.exports.link(show) || !nodes_.exports.link(add)) return nullptr;
    const auto group = value(node, "group");
    auto items = json::array();
    std::unordered_set<std::string> kinds;
    for (const auto& view : panelViews_) {
        const auto kind = view.value("kind", std::string{});
        if (kind.empty() || !kinds.insert(kind).second) continue;
        const auto provider = view.at("name").get<std::string>();
        const auto separator = provider.find("::");
        const auto locale =
            separator == std::string::npos ? std::string{} : provider.substr(0, separator) + ".titlebar";
        const auto args = json::array({kind, group});
        items.push_back({{"id", std::format("{}:{}", node, kind)},
                         {"kind", "action"},
                         {"label", kind},
                         {"locale", locale},
                         {"export", show},
                         {"args", args},
                         {"passWindow", true},
                         {"add", {{"export", add}, {"args", args}, {"passWindow", true}}}});
    }
    return menuGroup(node, name, std::move(items), true);
}

json MenuProjection::section(NodeId node, const std::string& name) const {
    const auto group = nodes_.blueprints.find("TitleBarGroup");
    const auto action = nodes_.blueprints.find("TitleBarAction");
    const auto choice = nodes_.blueprints.find("TitleBarChoice");
    const auto toggle = nodes_.blueprints.find("TitleBarToggle");
    const auto toggles = nodes_.blueprints.find("TitleBarToggles");
    const auto panels = nodes_.blueprints.find("TitleBarPanels");
    auto items = json::array();
    const auto append = [&](json item) {
        if (!item.is_null()) items.push_back(std::move(item));
    };
    for (const auto child : tree_.children(node)) {
        const auto info = tree_.info(child);
        if (info.state != NodeState::Active) continue;
        if (info.blueprint == group) {
            append(section(child, info.name));
        } else if (info.blueprint == action) {
            append(actionButton(child, info.name));
        } else if (info.blueprint == choice || info.blueprint == toggle) {
            append(linkedParameter(child, info.blueprint == toggle));
        } else if (info.blueprint == toggles) {
            const auto locale = text(child, "locale");
            for (const auto member : tree_.children(child)) {
                const auto memberInfo = tree_.info(member);
                if (memberInfo.state == NodeState::Active && memberInfo.blueprint == toggle)
                    append(linkedParameter(member, true, locale));
            }
        } else if (info.blueprint == panels) {
            append(panelMenu(child, info.name));
        }
    }
    return menuGroup(node, name, std::move(items));
}

json MenuProjection::categories(NodeId bar) const {
    const auto type = nodes_.blueprints.find("TitleBarCategory");
    auto result = json::array();
    for (const auto child : tree_.children(bar)) {
        const auto info = tree_.info(child);
        if (info.state != NodeState::Active || info.blueprint != type) continue;
        if (auto item = section(child, info.name); !item.is_null()) result.push_back(std::move(item));
    }
    return result;
}

Lattice::ExportId MenuProjection::target(NodeId from, std::string_view path, Lattice::ExportKind kind) const {
    if (!path.starts_with('/')) return Lattice::InvalidExportId;
    const auto slash = path.rfind('/');
    const auto owner = slash == 0 ? tree_.root(from) : resolveTitleBarNode(tree_, from, path.substr(0, slash));
    if (owner == Lattice::InvalidNodeId) return Lattice::InvalidExportId;
    const auto id = nodes_.exports.find(owner, path.substr(slash + 1));
    return exports_.kind(id) == kind ? id : Lattice::InvalidExportId;
}

json MenuProjection::actionButton(NodeId node, const std::string& name) const {
    const auto action = target(node, text(node, "action"), Lattice::ExportKind::Action);
    if (action == Lattice::InvalidExportId || exports_.requiredArguments(action) != 0) return nullptr;
    auto label = text(node, "label");
    if (label.empty()) label = name;
    json button{{"id", node},
                {"kind", "action"},
                {"export", action},
                {"label", std::move(label)},
                {"fallback", name},
                {"locale", text(node, "locale")},
                {"icon", text(node, "icon")}};
    if (const auto path = text(node, "enabledBy"); !path.empty()) {
        const auto flag = target(node, path, Lattice::ExportKind::Param);
        button["enabledBy"] = flag == Lattice::InvalidExportId ? json(nullptr) : json(flag);
    }
    return button;
}

json MenuProjection::actions(NodeId bar) const {
    const auto type = nodes_.blueprints.find("TitleBarAction");
    auto result = json::array();
    for (const auto child : tree_.children(bar)) {
        const auto info = tree_.info(child);
        if (info.state != NodeState::Active || info.blueprint != type) continue;
        if (auto item = actionButton(child, info.name); !item.is_null()) result.push_back(std::move(item));
    }
    return result;
}

}

Lattice::NodeId resolveTitleBarNode(const Lattice::TreeView& tree, Lattice::NodeId from, std::string_view path) {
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

json titleBarContents(Lattice::NodeSystem& nodes, Lattice::NodeId bar, const TitleBarLinkDescription& describeLink,
                      const json& panelViews) {
    const MenuProjection projection{nodes, describeLink, panelViews};
    return {{"categories", projection.categories(bar)}, {"actions", projection.actions(bar)}};
}

}
