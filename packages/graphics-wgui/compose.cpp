#include <Lattice/Composition.hpp>
#include <wgui/PanelSet.hpp>

// The scene of Graphics in the workspace: only its web module, Wgui shows it.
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
    .id = "Graphics-wgui",
    .name = "Graphics panels",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}, {.id = "Graphics"}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild) {}
