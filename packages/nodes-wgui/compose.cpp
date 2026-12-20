#include <Lattice/Composition.hpp>
#include <wgui/PanelView.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Nodes-wgui",
    .name = "Nodes panels",
    .description = "Wgui topology graph panel for Nodes",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}, {.id = "Nodes"}},
};

namespace {

auto composeTopology(Lattice::NodeBuild& node) {
    auto view = node.construct<PanelView>(PanelView{WGUI_PANELS, "nodes-topology"});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);
    return view;
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) { pkg.impl<PanelView, composeTopology>("Topology"); }
