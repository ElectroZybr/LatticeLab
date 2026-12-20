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

extern "C" void compose(Lattice::NodeBuild root) {
    using Bind = ActionRouter::BindEntry;
    auto router = root.construct<ActionRouter>(root.exports(), root.id()).share();
    router.table("binds", &ActionRouter::bindings)
        .stamp(&ActionRouter::revision)
        .resize(&ActionRouter::resize)
        .removeRow(&ActionRouter::removeRow)
        .findRow(&ActionRouter::findRow)
        .column("verb", &Bind::verb, &ActionRouter::setRowVerb)
        .column("triggers", &Bind::triggers, &ActionRouter::setRowTriggers)
        .column(
            "mode", [](const Bind& e) { return ActionRouter::modeName(e.mode); }, &ActionRouter::setRowMode)
        .column(
            "op", [](const Bind& e) { return ActionRouter::targetName(e.target); }, &ActionRouter::setRowOp)
        .column("delta", &Bind::delta, &ActionRouter::setRowDelta);
}
