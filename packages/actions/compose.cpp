#include <Lattice/Composition.hpp>
#include <actions/ActionRouter.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Actions",
    .name = "Actions",
    .description = "Abstract input routing (ActionRouter table loaded from TSV)",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
};

extern "C" void compose(NodeBuild root) {
    auto router = root.emplaceShared<ActionRouter, Lattice::Table>("binds", root.exports(), root.id());
    Lattice::exportTable(router);
    router.action("add", &ActionRouter::add, {"verb", "triggers", "mode", "op", "delta"});
    router.action("edit", &ActionRouter::edit, {"verb", "triggers", "mode", "op", "delta"});
    router.action("remove", &ActionRouter::remove, {"verb"});
}
