#include <array>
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

auto composeGroup(NodeBuild& node) {
    auto group = node.construct<RguiDock::Group>();
    group->name = std::string(node.name());
    group.param("active", &RguiDock::Group::active);
    group.param("left", &RguiDock::Group::left).range(0.0, 1.0).unit("ratio");
    group.param("top", &RguiDock::Group::top).range(0.0, 1.0).unit("ratio");
    group.param("right", &RguiDock::Group::right).range(0.0, 1.0).unit("ratio");
    group.param("bottom", &RguiDock::Group::bottom).range(0.0, 1.0).unit("ratio");
    group.param("tabs", &RguiDock::Group::tabs).choices({"standard", "icons", "segments", "title", "none"});
    group.param("edge", &RguiDock::Group::edge).choices({"top", "bottom", "left", "right"});
    group.param("collapsed", &RguiDock::Group::collapsed);

    auto exports = node.exports();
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

extern "C" void compose(NodeBuild) {}
