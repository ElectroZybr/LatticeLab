#include <Lattice/Composition.hpp>
#include <wgui/Workspace.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Wgui",
    .name = "Web GUI",
    .version = {0, 1, 0},
};

extern "C" void compose(NodeBuild root) {
    auto workspace = root.construct<Wgui::Workspace>();
    workspace.service(&Wgui::Workspace::run, &Wgui::Workspace::requestStop);
}
