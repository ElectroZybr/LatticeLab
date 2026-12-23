#include <Lattice/Composition.hpp>

#include "compute/Manager.hpp"

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Compute",
    .name = "Compute Runtime",
    .description = "Single-owner Compute::Runtime service, automatic Nodes device sync, tables, Manual/HEFT policy",
    .author = "ElectroZybr",
    .license = "GPL-3.0-only",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Nodes", .min = {1, 0, 0}}},
};

namespace {

using namespace Lattice;

auto composeManualPolicy(NodeBuild& slot) {
    auto policy = slot.construct<Compute::ManualPolicy, Compute::PolicyAPI>();
    auto mgr = slot.owner<Compute::Manager>();
    policy.onRetire(
        [mgrPtr = mgr.get(), alive = mgr ? mgr->aliveToken() : std::weak_ptr<int>{}](Compute::ManualPolicy& self) {
            if (!alive.expired()) mgrPtr->detachPolicy(&self);
        });
    return policy;
}

auto composeHeftPolicy(NodeBuild& slot) {
    auto policy = slot.construct<Compute::HeftPolicy, Compute::PolicyAPI>();
    auto mgr = slot.owner<Compute::Manager>();
    policy.onRetire(
        [mgrPtr = mgr.get(), alive = mgr ? mgr->aliveToken() : std::weak_ptr<int>{}](Compute::HeftPolicy& self) {
            if (!alive.expired()) mgrPtr->detachPolicy(&self);
        });
    policy.param("warmup_steps", &Compute::HeftPolicy::warmupStepsParam)
        .setter([](Compute::HeftPolicy& self, int64_t v) -> ParamResult {
            self.setWarmupSteps(static_cast<uint32_t>(v));
            return {};
        })
        .range(int64_t{1}, int64_t{100})
        .unit("count");
    policy.param("replan_interval", &Compute::HeftPolicy::replanIntervalParam)
        .setter([](Compute::HeftPolicy& self, int64_t v) -> ParamResult {
            self.setReplanInterval(static_cast<uint32_t>(v));
            return {};
        })
        .range(int64_t{1}, int64_t{10000})
        .unit("count");
    policy.param("hysteresis", &Compute::HeftPolicy::hysteresisParam)
        .setter([](Compute::HeftPolicy& self, double v) -> ParamResult {
            self.setHysteresis(v);
            return {};
        })
        .range(0.0, 0.95);
    policy.action("reprofile", &Compute::HeftPolicy::reprofile);
    return policy;
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<Compute::PolicyAPI, composeManualPolicy>("Manual");
    pkg.impl<Compute::PolicyAPI, composeHeftPolicy>("HEFT");
}

extern "C" void compose(Lattice::NodeBuild root) {
    auto manager = root.construct<Compute::Manager, Compute::ComputeAPI>().share();
    root.addSlot<Compute::PolicyAPI>("policy");

    manager.service(&Compute::Manager::run, &Compute::Manager::requestStop);
    manager.onMaintain(&Compute::Manager::maintain);
    manager.onRetire(&Compute::Manager::close);

    manager
        .param("programs_count", [](const Compute::Manager& self) { return static_cast<int64_t>(self.programCount()); })
        .unit("count")
        .watch(manager->programsRevision());

    manager
        .table("functions",
               [](const Compute::Manager& self) -> const std::vector<Compute::FunctionRow>& {
                   return self.tables().functions;
               })
        .stamp([](const Compute::Manager& self) { return self.tables().functionsStamp; })
        .column("program", &Compute::FunctionRow::program)
        .column("phase", &Compute::FunctionRow::phase)
        .column("predicted_us", &Compute::FunctionRow::predictedUs)
        .column("actual_us", &Compute::FunctionRow::actualUs)
        .column("hz", &Compute::FunctionRow::hz)
        .column("replans", &Compute::FunctionRow::replans);

    manager
        .table("placement",
               [](const Compute::Manager& self) -> const std::vector<Compute::PlacementRule>& {
                   return self.tables().placement;
               })
        .stamp([](const Compute::Manager& self) { return self.tables().placementStamp; })
        .resize([](Compute::Manager& self, size_t n) {
            self.editPlacement([n](Compute::PlacementTable& p) { p.resize(n); });
        })
        .column("program", &Compute::PlacementRule::program,
                [](Compute::Manager& self, size_t row, const std::string& v) {
                    self.editPlacement([row, &v](Compute::PlacementTable& p) { p.setProgram(row, v); });
                })
        .column("stage", &Compute::PlacementRule::stage,
                [](Compute::Manager& self, size_t row, const std::string& v) {
                    self.editPlacement([row, &v](Compute::PlacementTable& p) { p.setStage(row, v); });
                })
        .column("parts", &Compute::PlacementRule::parts,
                [](Compute::Manager& self, size_t row, const std::string& v) {
                    self.editPlacement([row, &v](Compute::PlacementTable& p) { p.setParts(row, v); });
                })
        .column("device", &Compute::PlacementRule::device,
                [](Compute::Manager& self, size_t row, const std::string& v) {
                    self.editPlacement([row, &v](Compute::PlacementTable& p) { p.setDevice(row, v); });
                });

    manager
        .table("ops",
               [](const Compute::Manager& self) -> const std::vector<Compute::OpRow>& { return self.tables().ops; })
        .stamp([](const Compute::Manager& self) { return self.tables().opsStamp; })
        .column("program", &Compute::OpRow::program)
        .column("id", &Compute::OpRow::id)
        .column("path", &Compute::OpRow::path)
        .column("part", &Compute::OpRow::part)
        .column("device", &Compute::OpRow::device)
        .column("backend", &Compute::OpRow::backend)
        .column("variant", &Compute::OpRow::variant)
        .column("in_place", &Compute::OpRow::inPlace);

    manager
        .table("edges",
               [](const Compute::Manager& self) -> const std::vector<Compute::EdgeRow>& { return self.tables().edges; })
        .stamp([](const Compute::Manager& self) { return self.tables().edgesStamp; })
        .column("program", &Compute::EdgeRow::program)
        .column("from", &Compute::EdgeRow::from)
        .column("to", &Compute::EdgeRow::to)
        .column("resource", &Compute::EdgeRow::resource)
        .column("part", &Compute::EdgeRow::part)
        .column("bytes", &Compute::EdgeRow::bytes)
        .column("cross_domain", &Compute::EdgeRow::crossDomain);

    manager
        .table(
            "model",
            [](const Compute::Manager& self) -> const std::vector<Compute::ModelRow>& { return self.tables().model; })
        .stamp([](const Compute::Manager& self) { return self.tables().modelStamp; })
        .column("program", &Compute::ModelRow::program)
        .column("stage", &Compute::ModelRow::stage)
        .column("device", &Compute::ModelRow::device)
        .column("rows", &Compute::ModelRow::rows)
        .column("us", &Compute::ModelRow::us)
        .column("samples", &Compute::ModelRow::samples);
}

extern "C" void configure(Lattice::NodeConfigure root) {
    auto* manager = root.self<Compute::Manager>();
    if (!manager) return;
    std::vector<Compute::Manager::CpuDeviceRef> cpus;
    for (const auto& entry : root.candidateNodes<Machine::CpuDevice>())
        cpus.push_back({std::string(entry.node.name()), entry.object});
    std::vector<Compute::Manager::GpuDeviceRef> gpus;
    for (const auto& entry : root.candidateNodes<Machine::GpuDevice>())
        gpus.push_back({std::string(entry.node.name()), entry.object});
    manager->configure(std::move(cpus), std::move(gpus), root.find<Compute::PolicyAPI>("policy"),
                       root.focus<Topology::TopologyAPI>());
}
