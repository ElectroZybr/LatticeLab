#include <string>

#include <Lattice/Composition.hpp>
#include <rgui/ViewAPI.hpp>
#include <rgui-dock/Dock.hpp>
#include <rgui-dock/Group.hpp>
#include <rgui-dock/GroupBounds.hpp>
#include <rgui-dock/Panel.hpp>

namespace {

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
    panel->name = std::string(node.name());
    panel.param("title", &RguiDock::Panel::title);
    return panel;
}

void configurePanel(NodeConfigure node) {
    if (auto* panel = node.self<RguiDock::Panel>()) {
        panel->view = node.find<Rgui::ViewAPI>("view");
        ++panel->version;
    }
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
        ++group->version;
    }
}

auto composeDock(NodeBuild& node) {
    auto dock = node.construct<RguiDock::Dock, Rgui::ViewAPI>(node.exports());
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
