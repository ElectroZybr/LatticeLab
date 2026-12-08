#include <Lattice/Composition.hpp>

#include <cstdint>
#include <string>

#include "units/Manager.hpp"

namespace {
using namespace Lattice;

auto makeTable(NodeBuild& parent, std::string_view name, std::initializer_list<std::string_view> cols, int dblIdx = -1,
               std::string_view dblCol = {}, int intIdx = -1, std::string_view intCol = {}) {
    auto table = parent.emplace<Units::ObservedTable, Lattice::Table>(name);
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
    Lattice::exportTable(table);
    return table;
}

} // namespace

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Units",
    .name = "Units",
    .description = "Open dimensional axes, prefix families, derived unit formulas, and display systems",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
};

extern "C" void compose(NodeBuild root) {
    auto prefixes = makeTable(root, "prefixes", {"Symbol", "Family", "Name", "Display"}, 2, "Scale", 4, "Auto");
    auto units = makeTable(root, "units", {"Symbol", "Def", "Name", "Prefixes", "Display"}, 2, "Offset");
    auto system = root.emplace<Units::DisplaySystem>("system");

    auto manager = root.construct<Units::Manager>(prefixes.get(), units.get(), system.get());
    auto& nodes = *manager.runtime();
    manager->attach(nodes, root.id());

    for (const auto& entry : Units::DisplaySystem::fields()) {
        system.param(entry.name, system.get()->*(entry.field))
            .setter([sys = system.get(), mgr = manager.get(), field = entry.field](const std::string& value) {
                auto res = sys->assign(field, value);
                if (res) mgr->sync();
                return res;
            });
    }

    const ExportId revId = nodes.exports.accessor<int64_t>(
        root.id(), "revision", [self = manager.get()] { return self->revision(); },
        [](const int64_t&) { return reject(ParamError::Invalid, "revision is read-only"); });
    nodes.exports.setUnit(revId, "count");
    nodes.exports.lock(revId, true);

    root.action<int64_t>("describe",
                         [self = manager.get()](ActionContext& ctx, int64_t id) {
                             if (auto info = self->describe(id)) ctx.emit(Value{std::move(*info)});
                         },
                         {"id"});
    root.action<std::string>(
        "resolve",
        [self = manager.get()](ActionContext& ctx, const std::string& expr) { ctx.emit(Value{self->resolve(expr)}); },
        {"expr"});
    root.action<int64_t, int64_t>("divide",
                                  [self = manager.get()](ActionContext& ctx, int64_t num, int64_t den) {
                                      ctx.emit(Value{self->divide(num, den)});
                                  },
                                  {"numerator", "denominator"});
    root.action<double, std::string, std::string>(
        "convert",
        [self = manager.get()](ActionContext& ctx, double v, const std::string& from, const std::string& to) {
            ctx.emit(Value{self->convert(v, from, to)});
        },
        {"value", "from", "to"});

    manager.status(manager->status);
    manager.onMaintain(&Units::Manager::maintain);
}
