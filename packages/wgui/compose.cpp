#include <Lattice/Composition.hpp>
#include <stdio/IOSubsystem.hpp>
#include <wgui/Bridge.hpp>
#include <wgui/Workspace.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Wgui",
    .name = "Web GUI",
    .version = {0, 1, 0},
    .dependencies = {{.id = "StdIo", .min = {1, 0, 0}}},
};

extern "C" void compose(NodeBuild root) {
    auto io = root.mount<IOSubsystem>();
    auto bridge = root.emplace<Wgui::Bridge>("bridge", root.exports(), root.tree(), root.statuses(), root.id());
    bridge.param("tick_ms", bridge->tickMs);
    bridge.param("peak_ms", bridge->peakMs);
    bridge.onMaintain(&Wgui::Bridge::tick);

    auto workspace = root.construct<Wgui::Workspace>(bridge, io.ref());
    workspace.service(&Wgui::Workspace::run, &Wgui::Workspace::requestStop);
}
