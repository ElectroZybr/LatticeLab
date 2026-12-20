#include <Lattice/Composition.hpp>
#include <telemetry-wgui/PlotStream.hpp>
#include <telemetry/Manager.hpp>
#include <wgui/DataStream.hpp>
#include <wgui/PanelView.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Telemetry-wgui",
    .name = "Telemetry panels",
    .description = "Wgui live plot panels and binary downsampled streaming for Telemetry",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}, {.id = "Telemetry"}},
};

namespace {

auto composePlot(Lattice::NodeBuild& node) {
    auto view = node.construct<PanelView>(PanelView{WGUI_PANELS, "telemetry-plot"});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);
    return view;
}

auto composePlotStream(Lattice::NodeBuild& node) {
    auto manager = node.focus<Telemetry::Manager>();
    return node.construct<TelemetryWgui::PlotStream, DataStreamAPI>(
        [manager](Lattice::NodeId id, std::string_view name) -> const Telemetry::Channel* {
            auto* m = manager.get();
            if (!m) return nullptr;
            return id != Lattice::InvalidNodeId ? m->findChannel(id) : m->findChannel(name);
        });
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<PanelView, composePlot>("Plot");
    pkg.impl<DataStreamAPI, composePlotStream>("PlotStream");
}
