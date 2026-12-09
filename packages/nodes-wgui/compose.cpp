#include <Lattice/Composition.hpp>
#include <wgui/PanelView.hpp>

namespace {

auto composeTopology(NodeBuild& node) {
    auto view = node.construct<PanelView>(PanelView{WGUI_PANELS, "nodes-topology"});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);
    return view;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<PanelView, composeTopology>("Topology"),
};

} // namespace

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Nodes-wgui",
    .name = "Nodes panels",
    .description = "Wgui topology graph panel for Nodes",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}, {.id = "Nodes"}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild) {}
