#include <Lattice/Composition.hpp>
#include <wgui/PanelView.hpp>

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

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<PanelView, composeTree>("Tree"),
    Lattice::implementation<PanelView, composeInspector>("Inspector"),
    Lattice::implementation<PanelView, composePackages>("Packages"),
    Lattice::implementation<PanelView, composePackage>("Package"),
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
