#include <Lattice/Composition.hpp>
#include <wgui/PanelSet.hpp>

// The panels of the Lattice tree: tree and inspector: only its web module, Wgui shows it.
namespace {
auto composePanels(NodeBuild& node) {
    auto panels = node.construct<PanelSet>(PanelSet{WGUI_PANELS});
    panels.param("web", &PanelSet::web);
    return panels;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<PanelSet, composePanels>("Panels"),
};
}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Lattice-wgui",
    .name = "Lattice panels",
    .description = "Core Wgui panels for any Lattice runtime: node tree and export inspector",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild) {}
