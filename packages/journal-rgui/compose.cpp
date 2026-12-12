#include <Lattice/Composition.hpp>
#include <journal-rgui/JournalPanel.hpp>
#include <rgui/ViewAPI.hpp>

namespace {

auto composeMessages(NodeBuild& node) {
    auto tree = node.tree();
    return node.construct<JournalRgui::JournalPanel, Rgui::ViewAPI>(tree, node.exports(), tree.root(node.id()));
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Rgui::ViewAPI, composeMessages>("Messages"),
};

} // namespace

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Journal-rgui",
    .name = "Journal Rgui panel",
    .description = "Live message journal panel for Rgui",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Rgui"}, {.id = "Journal"}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild) {}
