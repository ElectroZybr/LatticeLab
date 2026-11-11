#include <Lattice/Composition.hpp>
#include <lattice-tools/TextTheme.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Theme",
    .version = {1, 0, 0},
};

// The palette of the process (`TextTheme::system()`), a param per style: the console and Logger color with it,
// pages of Wgui read the params.
extern "C" void compose(NodeBuild root) {
    auto palette = root.branch("palette");
    for (auto& entry : Lattice::TextTheme::system().entries()) palette.param(entry.name, entry.style);
}
