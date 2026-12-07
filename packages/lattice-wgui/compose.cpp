#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <wgui/PanelView.hpp>
#include <wgui/TitleBarWidget.hpp>

// The panels of the Lattice tree: tree, inspector, package list and package details.
namespace {
auto makePanel(NodeBuild& node, std::string_view kind) {
    auto view = node.construct<PanelView>(PanelView{WGUI_PANELS, std::string(kind)});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);
    return view;
}

auto composeTree(NodeBuild& node) { return makePanel(node, "tree"); }
auto composeInspector(NodeBuild& node) { return makePanel(node, "inspector"); }
auto composePackages(NodeBuild& node) { return makePanel(node, "packages"); }
auto composePackage(NodeBuild& node) { return makePanel(node, "package"); }

std::string lower(std::string_view text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return result;
}

Lattice::Array searchTree(const Lattice::TreeView& tree, const ExportsView& exports, Lattice::NodeId root,
                          std::string_view query) {
    const auto needle = lower(query);
    if (needle.empty()) return {};
    struct Match {
        int rank;
        Lattice::Object entry;
    };
    std::vector<Match> matches;
    for (const auto& [node, depth] : tree.subtree(root)) {
        const auto info = tree.info(node);
        if (info.state != Lattice::NodeState::Active) continue;
        const auto path = tree.path(node);
        const auto pathKey = lower(path);
        const auto append = [&](std::string_view kind, std::string_view name, std::optional<Lattice::ExportId> id) {
            const auto number = "#" + std::to_string(id.value_or(node));
            const auto key = lower(name);
            const auto address = id ? pathKey + "/" + key : pathKey;
            int rank = 3;
            if (needle == key || needle == number || needle == address)
                rank = 0;
            else if (key.starts_with(needle))
                rank = 1;
            else if (key.contains(needle))
                rank = 2;
            else if (!address.contains(needle))
                return;
            Lattice::Object entry{
                {"kind", std::string(kind)}, {"name", std::string(name)}, {"path", path}, {"node", int64_t(node)}};
            if (id) entry.emplace("id", int64_t(*id));
            matches.push_back({rank, std::move(entry)});
        };
        append("node", tree.label(node), std::nullopt);
        for (const auto id : exports.owned(node)) {
            const auto kind = exports.kind(id) == Lattice::ExportKind::Param ? "param" : "action";
            append(kind, exports.name(id), id);
        }
    }
    std::ranges::stable_sort(matches, {}, &Match::rank);
    constexpr size_t limit = 24;
    Lattice::Array result;
    for (size_t index = 0; index < std::min(limit, matches.size()); ++index)
        result.emplace_back(std::move(matches[index].entry));
    return result;
}

auto composeTreeSearch(NodeBuild& node) {
    auto widget = node.construct<TitleBarWidget>(TitleBarWidget{WGUI_PANELS, "tree-search"});
    widget.param("web", &TitleBarWidget::web);
    widget.param("kind", &TitleBarWidget::kind);
    auto& runtime = *widget.runtime();
    const Lattice::TreeView tree{runtime};
    node.action<std::string>("search",
                             [tree, exports = ExportsView{runtime}, root = tree.root(widget.id())](
                                 Lattice::ActionContext& context, const std::string& query) {
                                 context.emit(Lattice::Value{searchTree(tree, exports, root, query)});
                             },
                             {"query"});
    return widget;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<PanelView, composeTree>("Tree"),
    Lattice::implementation<PanelView, composeInspector>("Inspector"),
    Lattice::implementation<PanelView, composePackages>("Packages"),
    Lattice::implementation<PanelView, composePackage>("Package"),
    Lattice::implementation<TitleBarWidget, composeTreeSearch>("TreeSearch"),
};
}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Lattice-wgui",
    .name = "Lattice panels",
    .description = "Core Wgui panels for any Lattice runtime: node tree, inspector, and package manager",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild) {}
