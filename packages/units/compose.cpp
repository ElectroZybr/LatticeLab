#include <Lattice/Composition.hpp>

#include <string>

#include "units/Manager.hpp"

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Units",
    .name = "Units",
    .description = "Open dimensional axes, prefix families, derived unit formulas, and display systems",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
};

extern "C" void compose(Lattice::NodeBuild root) {
    auto system = root.emplace<Units::DisplaySystem>("system");

    auto manager = root.construct<Units::Manager>(system.get());
    manager->attach(root.exports(), root.tree());
    manager.onMaintain(&Units::Manager::maintain);
    manager.status(manager->status);

    root.table("prefixes", manager->prefixes());
    root.table("units", manager->units());

    for (const auto& entry : Units::DisplaySystem::fields()) {
        system.param(entry.name, system.get()->*(entry.field))
            .setter([sys = system.get(), mgr = manager.get(), field = entry.field](const std::string& value) {
                auto res = sys->assign(field, value);
                if (res) mgr->sync();
                return res;
            });
    }

    manager.param("revision", &Units::Manager::revision).unit("count").watch(manager->revisionMark);

    manager.action("describe", &Units::Manager::describe, {"id"});
    manager.action("resolve", &Units::Manager::resolve, {"expr"});
    manager.action("divide", &Units::Manager::divide, {"numerator", "denominator"});
    manager.action("convert", &Units::Manager::convert, {"value", "from", "to"});
}
