#include <Lattice/Composition.hpp>

#include "scheduler/Manager.hpp"
#include "scheduler/Tables.hpp"

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Scheduler",
    .name = "Placement Scheduler",
    .description = "Global HEFT placement coordinator over SchedulableAPI programs and TopologyAPI routes",
    .author = "ElectroZybr",
    .license = "GPL-3.0-only",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
};

namespace {

using namespace Lattice;

auto composeManualPolicy(NodeBuild& slot) { return slot.construct<Scheduler::ManualPolicy, Scheduler::PolicyAPI>(); }

auto composeHeftPolicy(NodeBuild& slot) {
    auto policy = slot.construct<Scheduler::HeftPolicy, Scheduler::PolicyAPI>();
    policy.param("warmup_steps", &Scheduler::HeftPolicy::warmupSteps).range(int64_t{1}, int64_t{100}).unit("count");
    policy.param("replan_interval", &Scheduler::HeftPolicy::replanInterval)
        .range(int64_t{1}, int64_t{10000})
        .unit("count");
    policy.param("hysteresis", &Scheduler::HeftPolicy::hysteresis).range(0.0, 0.95);
    policy.action("reprofile", &Scheduler::HeftPolicy::reprofile);
    return policy;
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<Scheduler::PolicyAPI, composeManualPolicy>("Manual");
    pkg.impl<Scheduler::PolicyAPI, composeHeftPolicy>("HEFT");
}

extern "C" void compose(Lattice::NodeBuild root) {
    root.addSlot<Scheduler::PolicyAPI>("policy");

    auto manager = root.construct<Scheduler::Manager>();
    manager.onMaintain(&Scheduler::Manager::maintain);
    manager.onRetire(&Scheduler::Manager::close);

    manager.table("programs", &Scheduler::Manager::programsEntriesUnlocked)
        .lock(&Scheduler::Manager::programsLock)
        .stamp(&Scheduler::Manager::programsStampUnlocked)
        .column("program", &Scheduler::ProgramRow::program)
        .column("phase", &Scheduler::ProgramRow::phase)
        .column("placement", &Scheduler::ProgramRow::placement)
        .column("predicted_us", &Scheduler::ProgramRow::predictedUs)
        .column("actual_us", &Scheduler::ProgramRow::actualUs)
        .column("replans", &Scheduler::ProgramRow::replans);

    manager.table("model", &Scheduler::Manager::modelEntriesUnlocked)
        .lock(&Scheduler::Manager::modelLock)
        .stamp(&Scheduler::Manager::modelStampUnlocked)
        .column("program", &Scheduler::ModelRow::program)
        .column("stage", &Scheduler::ModelRow::stage)
        .column("device", &Scheduler::ModelRow::device)
        .column("rows", &Scheduler::ModelRow::rows)
        .column("us", &Scheduler::ModelRow::us)
        .column("samples", &Scheduler::ModelRow::samples);

    manager
        .param("programs_count",
               [](const Scheduler::Manager& self) { return static_cast<int64_t>(self.programCount()); })
        .unit("count")
        .watch(manager->programsRevision);
}

extern "C" void configure(Lattice::NodeConfigure root) {
    auto* manager = root.self<Scheduler::Manager>();
    if (!manager) return;
    manager->setPolicy(root.find<Scheduler::PolicyAPI>("policy"));
    manager->setTopology(root.focus<Topology::TopologyAPI>());
    std::vector<Scheduler::Manager::ProgramRef> programs;
    for (const auto& entry : root.candidateNodes<Parallel::SchedulableAPI>())
        programs.push_back({entry.node.id(), entry.node.path(), entry.object});
    manager->setPrograms(std::move(programs));
}
