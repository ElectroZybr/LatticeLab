#include <Lattice/Composition.hpp>
#include <checks/Runner.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Checks",
    .name = "Checks",
    .description = "Runtime checks and benchmark runner",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
};

extern "C" void compose(Lattice::NodeBuild root) {
    auto runner = root.emplace<Runner>("run");
    runner.action("run", &Runner::run, {"name"});
    runner.action("list", &Runner::list);
    runner.action("view", &Runner::view, {"name"});
}
