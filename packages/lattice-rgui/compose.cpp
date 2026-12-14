#include <Lattice/Composition.hpp>
#include <lattice-rgui/Panels.hpp>
#include <rgui/ViewAPI.hpp>

namespace {

template<class Panel>
auto composePanel(NodeBuild& node) {
    auto tree = node.tree();
    return node.construct<Panel, Rgui::ViewAPI>(tree, node.exports(), tree.root(node.id()));
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Rgui::ViewAPI, composePanel<LatticeRgui::TreePanel>>("Tree"),
    Lattice::implementation<Rgui::ViewAPI, composePanel<LatticeRgui::InspectorPanel>>("Inspector"),
    Lattice::implementation<Rgui::ViewAPI, composePanel<LatticeRgui::PackagesPanel>>("Packages"),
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
