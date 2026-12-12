#include <Lattice/Composition.hpp>
#include <lattice-rgui/Panels.hpp>
#include <rgui/ViewAPI.hpp>

namespace {

auto composeTree(NodeBuild& node) {
    auto tree = node.tree();
    return node.construct<LatticeRgui::TreePanel, Rgui::ViewAPI>(tree, node.exports(), tree.root(node.id()));
}

auto composeInspector(NodeBuild& node) {
    auto tree = node.tree();
    return node.construct<LatticeRgui::InspectorPanel, Rgui::ViewAPI>(tree, node.exports(), tree.root(node.id()));
}

auto composePackages(NodeBuild& node) {
    auto tree = node.tree();
    return node.construct<LatticeRgui::PackagesPanel, Rgui::ViewAPI>(tree, node.exports(), tree.root(node.id()));
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Rgui::ViewAPI, composeTree>("Tree"),
    Lattice::implementation<Rgui::ViewAPI, composeInspector>("Inspector"),
    Lattice::implementation<Rgui::ViewAPI, composePackages>("Packages"),
};

} // namespace

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Lattice-rgui",
    .name = "Lattice Rgui panels",
    .description = "Native Tree, Inspector, and Packages panels for Rgui",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Rgui"}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild) {}
