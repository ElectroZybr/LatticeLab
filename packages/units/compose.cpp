#include <Lattice/Composition.hpp>

#include <cstdint>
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

namespace {

using namespace Lattice;

auto makeTable(NodeBuild& parent, std::string_view name, std::initializer_list<std::string_view> cols, int dblIdx = -1,
               std::string_view dblCol = {}, int intIdx = -1, std::string_view intCol = {}) {
    auto table = parent.emplace<Lattice::BasicTable, Lattice::Table>(name);
    const int total = static_cast<int>(cols.size()) + (dblIdx >= 0 ? 1 : 0) + (intIdx >= 0 ? 1 : 0);
    auto it = cols.begin();
    for (int i = 0; i < total; ++i) {
        if (i == dblIdx)
            table->addColumn<double>(std::string(dblCol));
        else if (i == intIdx)
            table->addColumn<int64_t>(std::string(intCol));
        else
            table->addColumn<std::string>(std::string(*it++));
    }
    table.table();
    return table;
}

} // namespace

extern "C" void compose(Lattice::NodeBuild root) {
    auto prefixes = makeTable(root, "prefixes", {"Symbol", "Family", "Name", "Display"}, 2, "Scale", 4, "Auto");
    auto units = makeTable(root, "units", {"Symbol", "Def", "Name", "Prefixes", "Display"}, 2, "Offset");
    auto system = root.emplace<Units::DisplaySystem>("system");

    auto manager = root.construct<Units::Manager>(prefixes.get(), units.get(), system.get());
    manager->attach(root.exports(), root.tree());
    manager.onMaintain(&Units::Manager::maintain);
    manager.status(manager->status);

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
