#include <algorithm>
#include <array>
#include <cmath>
#include <string>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/MetaAccess.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui-dock/Dock.hpp>
#include <rgui-dock/Group.hpp>
#include <rgui-dock/Panel.hpp>

namespace {

using namespace Lattice;

std::string stripRootPrefix(std::string path) {
    if (path == "Root") return "/";
    if (path.starts_with("Root/")) return path.substr(4);
    if (!path.empty() && path.front() != '/') path.insert(path.begin(), '/');
    return path;
}

auto composePlaceholder(NodeBuild& node) {
    return node.construct<RguiDock::PlaceholderView, Rgui::ViewAPI>(std::string(node.name()));
}

auto composePanel(NodeBuild& node) {
    node.addSlot<Rgui::ViewAPI>("view");
    auto panel = node.construct<RguiDock::Panel>();
    panel->id = node.id();
    panel->generation = panel.generation();
    panel->name = std::string(node.name());
    panel.param("title", &RguiDock::Panel::title);
    return panel;
}

void configurePanel(NodeConfigure node) {
    if (auto* panel = node.self<RguiDock::Panel>()) panel->view = node.find<Rgui::ViewAPI>("view");
}

void bindSide(Lattice::ObjectBuild<RguiDock::Group>& group, NodeBuild& node, int side) {
    auto ex = node.exports();
    const auto g = group.get();
    auto setter = [g, ex, side](const double& val) -> Lattice::ParamResult {
        if (!std::isfinite(val) || val < 0.0 || val > 1.0)
            return Lattice::reject(Lattice::ParamError::Range, "side must be in [0, 1]");
        double clamped = val;
        if (g->siblings && !g->siblings->empty()) {
            const Lattice::ExportId src = g->sideExports[side];
            const size_t lim = ex.exists() ? static_cast<size_t>(ex.size()) + 1 : 0;
            auto followsSrc = [&](Lattice::ExportId id) {
                if (id == src) return true;
                if (!ex.exists() || src == Lattice::InvalidExportId || id == Lattice::InvalidExportId) return false;
                for (size_t hop = 0; hop < lim; ++hop) {
                    const auto* ln = ex.link(id);
                    if (!ln || ln->target == Lattice::InvalidExportId || ln->target == id) break;
                    if (ln->target == src) return true;
                    id = ln->target;
                }
                return false;
            };
            std::vector<RguiDock::GroupBounds> bounds;
            bounds.reserve(g->siblings->size());
            for (const RguiDock::Group* sib : *g->siblings) {
                if (!sib) continue;
                RguiDock::GroupBounds gb{.sides = sib->sides(), .collapsedAxis = sib->collapsed ? sib->edgeAxis() : -1};
                for (int s = 0; s < 4; ++s) {
                    if (ex.exists() && sib->sideExports[s] != Lattice::InvalidExportId)
                        if (auto v = ex.value(sib->sideExports[s]); v && v->is<double>())
                            gb.sides[s] = v->get<double>();
                    gb.moves[s] = (sib == g && s == side) || followsSrc(sib->sideExports[s]);
                }
                bounds.push_back(gb);
            }
            const auto rng = RguiDock::groupSideRange(bounds, side % 2, 0.08);
            clamped = std::clamp(clamped, rng[0], rng[1]);
        }
        g->setSide(side, clamped);
        return {};
    };
    static constexpr double RguiDock::Group::* members[4] = {
        &RguiDock::Group::left,
        &RguiDock::Group::top,
        &RguiDock::Group::right,
        &RguiDock::Group::bottom,
    };
    group.param(RguiDock::GroupSides[side], members[side]).range(0.0, 1.0).unit("ratio").setter(std::move(setter));
}

auto composeGroup(NodeBuild& node) {
    auto group = node.construct<RguiDock::Group>();
    group->name = std::string(node.name());
    group.param("active", &RguiDock::Group::active);
    auto exports = node.exports();
    for (int side = 0; side < 4; ++side) bindSide(group, node, side);
    group.param("tabs", &RguiDock::Group::tabs).choices({"standard", "icons", "segments", "title", "none"});
    group.param("edge", &RguiDock::Group::edge).choices({"top", "bottom", "left", "right"});
    group.param("collapsed", &RguiDock::Group::collapsed);

    group->activeExport = exports.find(node.id(), "active");
    group->collapsedExport = exports.find(node.id(), "collapsed");
    for (int side = 0; side < 4; ++side) group->sideExports[side] = exports.find(node.id(), RguiDock::GroupSides[side]);
    return group;
}

void configureGroup(NodeConfigure node) {
    if (auto* group = node.self<RguiDock::Group>()) {
        group->nodePath = stripRootPrefix(node.path());
        group->panels = node.children<RguiDock::Panel>();
    }
}

NodeId childNamed(const NodeSystem& nodes, NodeId owner, std::string_view name) {
    for (const auto child : nodes.registry.children(owner))
        if (nodes.registry.require(child).name == name) return child;
    throw Exception<RguiDock::Dock>("Missing child '{}' of node #{}", name, owner);
}

void transferPanel(NodeSystem& nodes, NodeId dock, RguiDock::Panel& panel) {
    const TreeView tree{nodes};
    const ExportsView exports{nodes};
    const auto window = tree.parent(tree.parent(dock));
    if (panel.home != InvalidNodeId) {
        if (!tree.contains(panel.home) || tree.generation(panel.home) != panel.homeGeneration)
            throw Exception<RguiDock::Dock>("The original panel group is gone");
        nodes.builder.move(panel.id, panel.home);
        panel.home = InvalidNodeId;
        ActionContext close{window};
        exports.invoke(exports.find(window, "close"), close);
        return;
    }
    const auto owner = tree.parent(window);
    ActionContext create{owner};
    const std::array<Value, 2> args{Value{std::string{}}, Value{std::string{"Rgui::Frame"}}};
    exports.invoke(exports.find(owner, "new_window"), create, args);
    const auto popout = childNamed(nodes, owner, std::get<Value>(create.output().front()).get<std::string>());
    try {
        const auto decorated = exports.resolveExport(exports.find(popout, "decorated"));
        (void)exports.set(decorated, Value{true});
        const auto frame = childNamed(nodes, popout, "frame");
        const auto choice = exports.resolveExport(exports.find(frame, "content"));
        if (const auto result = exports.set(choice, Value{std::string{"Rgui-dock::Dock"}}); !result)
            throw Exception<RguiDock::Dock>("{}", result.rejection().message);
        const auto content = childNamed(nodes, frame, "content");
        const auto group = nodes.builder.add(content, nodes.blueprints.find("Rgui-dock::Group"), "panel");
        const auto home = tree.parent(panel.id);
        const auto generation = tree.generation(home);
        nodes.builder.move(panel.id, group);
        panel.home = home;
        panel.homeGeneration = generation;
    } catch (...) {
        nodes.builder.del(owner, popout);
        throw;
    }
}

auto composeDock(NodeBuild& node) {
    auto dock = node.construct<RguiDock::Dock, Rgui::ViewAPI>(node.exports());
    dock->transfer = [&nodes = Meta::system(node), id = node.id()](RguiDock::Panel& panel) {
        transferPanel(nodes, id, panel);
    };
    dock.param("snap_px", &RguiDock::Dock::snapPx).range(0.0, 64.0).unit("px");
    dock.param("opaque_panels", &RguiDock::Dock::opaquePanels);
    return dock;
}

void configureDock(NodeConfigure node) {
    if (auto* dock = node.self<RguiDock::Dock>()) dock->setGroups(node.children<RguiDock::Group>());
}

} // namespace

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<RguiDock::Panel, composePanel>("Panel", configurePanel),
    Lattice::implementation<RguiDock::Group, composeGroup>("Group", configureGroup),
    Lattice::implementation<Rgui::ViewAPI, composeDock>("Dock", configureDock),
    Lattice::implementation<Rgui::ViewAPI, composePlaceholder>("Placeholder"),
};

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Rgui-dock",
    .name = "Rgui Docking Compositor",
    .description = "Optional multi-group docking compositor (Group/Panel/tabs/splitters) for Rgui",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Rgui", .min = {0, 1, 0}}},
    .implementations = implementations,
};
