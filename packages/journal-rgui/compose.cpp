#include <Lattice/Composition.hpp>
#include <journal-rgui/JournalPanel.hpp>
#include <rgui/ViewAPI.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Journal-rgui",
    .name = "Journal Rgui panel",
    .description = "Live message journal panel for Rgui",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Rgui"}, {.id = "Journal"}},
};

namespace {

auto composeMessages(Lattice::NodeBuild& node) {
    auto tree = node.tree();
    return node.construct<JournalRgui::JournalPanel, Rgui::ViewAPI>(tree, node.exports(), tree.root(node.id()));
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) { pkg.impl<Rgui::ViewAPI, composeMessages>("Messages"); }
