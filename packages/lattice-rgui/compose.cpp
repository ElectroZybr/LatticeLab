#include <Lattice/Composition.hpp>
#include <lattice-rgui/Panels.hpp>
#include <rgui/ViewAPI.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Lattice-rgui",
    .name = "Lattice Rgui panels",
    .description = "Native Tree, Inspector, and Packages panels for Rgui",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Rgui"}},
};

namespace {

template<class Panel>
auto composePanel(Lattice::NodeBuild& node) {
    auto tree = node.tree();
    return node.construct<Panel, Rgui::ViewAPI>(tree, node.exports(), tree.root(node.id()));
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<Rgui::ViewAPI, composePanel<LatticeRgui::TreePanel>>("Tree");
    pkg.impl<Rgui::ViewAPI, composePanel<LatticeRgui::InspectorPanel>>("Inspector");
    pkg.impl<Rgui::ViewAPI, composePanel<LatticeRgui::PackagesPanel>>("Packages");
}
