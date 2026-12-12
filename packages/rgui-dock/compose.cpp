#include <string>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/MetaAccess.hpp>
#include <Lattice/kernel/NodeSystem.hpp>
#include <rgui/ViewAPI.hpp>
#include <rguidock/Dock.hpp>
#include <rguidock/Group.hpp>
#include <rguidock/GroupBounds.hpp>
#include <rguidock/Panel.hpp>

namespace {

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
    for (int side = 0; side < 4; ++side) group->sideExports[side] = exports.find(node.id(), RguiDock::GroupSides[side]);
    return group;
}

void configureGroup(NodeConfigure node) {
    if (auto* group = node.self<RguiDock::Group>()) {
        group->panels = node.children<RguiDock::Panel>();
        ++group->version;
    }
}

auto composeDock(NodeBuild& node) {
    auto exports = node.exports();
    auto& system = Lattice::Meta::system(node);
    auto dock = node.construct<RguiDock::Dock, Rgui::ViewAPI>(exports);

    auto setParam = [&](Lattice::NodeId owner, std::string_view name, Lattice::Value value) {
        if (const auto id = exports.find(owner, name); id != Lattice::InvalidExportId)
            (void)exports.set(exports.resolveExport(id), value);
    };

    // Default 3-group IDE layout wired with Lattice &-links:
    // navigation (left) | workspace (top-right) / activity (bottom-right)
    const auto navId = node.compose("Rgui-dock::Group", "navigation");
    setParam(navId, "left", Lattice::Value{0.0});
    setParam(navId, "top", Lattice::Value{0.0});
    setParam(navId, "right", Lattice::Value{0.22});
    setParam(navId, "bottom", Lattice::Value{1.0});
    setParam(navId, "tabs", Lattice::Value{std::string("title")});
    setParam(navId, "active", Lattice::Value{std::string("explorer")});
    {
        NodeBuild navNode{navId, system};
        const auto p = navNode.compose("Rgui-dock::Panel", "explorer");
        setParam(p, "title", Lattice::Value{std::string("Explorer")});
        setParam(p, "view", Lattice::Value{std::string("Rgui-dock::Placeholder")});
    }

    const auto wsId = node.compose("Rgui-dock::Group", "workspace");
    setParam(wsId, "top", Lattice::Value{0.0});
    setParam(wsId, "right", Lattice::Value{1.0});
    setParam(wsId, "bottom", Lattice::Value{0.72});
    setParam(wsId, "tabs", Lattice::Value{std::string("standard")});
    setParam(wsId, "active", Lattice::Value{std::string("welcome")});
    {
        NodeBuild wsNode{wsId, system};
        const auto p1 = wsNode.compose("Rgui-dock::Panel", "welcome");
        setParam(p1, "title", Lattice::Value{std::string("Welcome")});
        setParam(p1, "view", Lattice::Value{std::string("Rgui::Welcome")});
        const auto p2 = wsNode.compose("Rgui-dock::Panel", "scene");
        setParam(p2, "title", Lattice::Value{std::string("Scene")});
        setParam(p2, "view", Lattice::Value{std::string("Rgui-dock::Placeholder")});
    }

    const auto actId = node.compose("Rgui-dock::Group", "activity");
    setParam(actId, "right", Lattice::Value{1.0});
    setParam(actId, "bottom", Lattice::Value{1.0});
    setParam(actId, "tabs", Lattice::Value{std::string("standard")});
    setParam(actId, "active", Lattice::Value{std::string("output")});
    {
        NodeBuild actNode{actId, system};
        const auto p = actNode.compose("Rgui-dock::Panel", "output");
        setParam(p, "title", Lattice::Value{std::string("Output")});
        setParam(p, "view", Lattice::Value{std::string("Rgui-dock::Placeholder")});
    }

    const auto navRight = exports.find(navId, "right");
    const auto wsLeft = exports.find(wsId, "left");
    const auto wsBottom = exports.find(wsId, "bottom");
    const auto actLeft = exports.find(actId, "left");
    const auto actTop = exports.find(actId, "top");
    if (wsLeft != Lattice::InvalidExportId && navRight != Lattice::InvalidExportId)
        (void)system.exports.follow(wsLeft, navRight, "&../Group:navigation/right");
    if (actLeft != Lattice::InvalidExportId && navRight != Lattice::InvalidExportId)
        (void)system.exports.follow(actLeft, navRight, "&../Group:navigation/right");
    if (actTop != Lattice::InvalidExportId && wsBottom != Lattice::InvalidExportId)
        (void)system.exports.follow(actTop, wsBottom, "&../Group:workspace/bottom");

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
