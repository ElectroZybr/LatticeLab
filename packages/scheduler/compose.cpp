#include <Lattice/Composition.hpp>

#include "scheduler/Manager.hpp"
#include "scheduler/Tables.hpp"

namespace {

using namespace Lattice;

auto composeManualPolicy(NodeBuild& slot) { return slot.construct<Scheduler::ManualPolicy, Scheduler::PolicyAPI>(); }

auto composeHeftPolicy(NodeBuild& slot) {
    auto policy = slot.construct<Scheduler::HeftPolicy, Scheduler::PolicyAPI>();
    policy.param("warmup_steps", &Scheduler::HeftPolicy::warmupSteps).range(1u, 100u).unit("count");
    policy.param("replan_interval", &Scheduler::HeftPolicy::replanInterval).range(1u, 10000u).unit("count");
    policy.param("hysteresis", &Scheduler::HeftPolicy::hysteresis).range(0.0, 0.95);
    policy.action("reprofile", [](Scheduler::HeftPolicy& self, ActionContext&) { self.reprofile(); });
    return policy;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<Scheduler::PolicyAPI, composeManualPolicy>("Manual"),
    Lattice::implementation<Scheduler::PolicyAPI, composeHeftPolicy>("HEFT"),
};

} // namespace

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Scheduler",
    .name = "Placement Scheduler",
    .description = "Global HEFT placement coordinator over SchedulableAPI programs and TopologyAPI routes",
    .author = "ElectroZybr",
    .license = "GPL-3.0-only",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    root.addSlot<Scheduler::PolicyAPI>("policy");

    auto programsTable = root.emplace<Scheduler::ProgramsTable, Lattice::Table>("programs");
    Lattice::exportTable(programsTable);

    auto modelTable = root.emplace<Scheduler::ModelTable, Lattice::Table>("model");
    Lattice::exportTable(modelTable);

    auto manager = root.construct<Scheduler::Manager>(programsTable, modelTable);
    auto& nodes = *manager.runtime();
    manager->attach(nodes, nodes.ops.root(root.id()), root.id());
    manager.onMaintain(&Scheduler::Manager::maintain);
    manager.onRetire(&Scheduler::Manager::close);

    Scheduler::Manager* managerPtr = manager.operator->();
    const ExportId countId = nodes.exports.accessor<int64_t>(
        root.id(), "programs_count", [managerPtr] { return static_cast<int64_t>(managerPtr->programCount()); },
        [](const int64_t&) -> ParamResult { return Lattice::reject(ParamError::Invalid, "read-only"); });
    nodes.exports.setUnit(countId, "count");
    nodes.exports.lock(countId, true);
    manager->setOnProgramsCountChanged([exports = &nodes.exports, countId] { exports->markChanged(countId); });
}

extern "C" void configure(NodeConfigure) {}
