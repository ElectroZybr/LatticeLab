#include <Lattice/Composition.hpp>
#include <set>
#include <string>
#include <vector>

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

namespace Compute::Detail {

/// Read-only узел одной программы `Compute` (синхронизируется из снимков `Manager` в `onMaintain`).
class Program final {
public:
    Program(Manager* manager, std::weak_ptr<int> alive, std::string nodeName)
        : manager_(manager), alive_(std::move(alive)), nodeName_(std::move(nodeName)) {}

    const ProgramViewSnapshot& view() const noexcept {
        static const ProgramViewSnapshot empty;
        if (alive_.expired() || !manager_) return empty;
        const auto* found = manager_->program(nodeName_);
        return found ? *found : empty;
    }

    void maintain() {
        const auto& v = view();
        Metrics cur{v.phase,    v.steps,       v.replans, v.inPlaceReuses, v.cowFallbacks, v.crossDomainCopies,
                    v.actualUs, v.predictedUs, v.hz};
        if (cur == last_) return;
        last_ = std::move(cur);
        revision.bump();
    }

    void setMaxBuffers(size_t row, int64_t maxBuffers) {
        if (!alive_.expired() && manager_) manager_->setProgramDataMaxBuffers(nodeName_, row, maxBuffers);
    }

    Lattice::Revision revision;

private:
    struct Metrics {
        std::string phase;
        int64_t steps = -1, replans = -1, inPlace = -1, cow = -1, copies = -1;
        double actualUs = -1.0, predictedUs = -1.0, hz = -1.0;
        bool operator==(const Metrics&) const = default;
    };

    Manager* manager_ = nullptr;
    std::weak_ptr<int> alive_;
    std::string nodeName_;
    Metrics last_;
};

} // namespace Compute::Detail

namespace {

using namespace Lattice;
using Program = Compute::Detail::Program;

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
    policy.onMaintain(&Compute::HeftPolicy::maintain);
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
    policy.table("model", &Compute::HeftPolicy::model)
        .stamp(&Compute::HeftPolicy::modelStamp)
        .column("program", &Compute::ModelRow::program)
        .column("stage", &Compute::ModelRow::stage)
        .column("device", &Compute::ModelRow::device)
        .column("rows", &Compute::ModelRow::rows)
        .column("us", &Compute::ModelRow::us)
        .column("samples", &Compute::ModelRow::samples);
    return policy;
}

auto composeProgram(NodeBuild& node) {
    auto mgr = node.owner<Compute::Manager>();
    auto prog =
        node.construct<Program>(mgr.get(), mgr ? mgr->aliveToken() : std::weak_ptr<int>{}, std::string(node.name()));
    prog.onMaintain(&Program::maintain);
    prog.param("program", [](const Program& self) { return self.view().name; }).watch(prog->revision);
    prog.param("phase", [](const Program& self) { return self.view().phase; }).watch(prog->revision);
    prog.param("steps", [](const Program& self) { return self.view().steps; }).unit("count").watch(prog->revision);
    prog.param("actual_us", [](const Program& self) { return self.view().actualUs; }).unit("us").watch(prog->revision);
    prog.param("predicted_us", [](const Program& self) { return self.view().predictedUs; })
        .unit("us")
        .watch(prog->revision);
    prog.param("hz", [](const Program& self) { return self.view().hz; }).unit("Hz").watch(prog->revision);
    prog.param("replans", [](const Program& self) { return self.view().replans; }).unit("count").watch(prog->revision);
    prog.param("in_place", [](const Program& self) { return self.view().inPlaceReuses; })
        .unit("count")
        .watch(prog->revision);
    prog.param("cow", [](const Program& self) { return self.view().cowFallbacks; }).unit("count").watch(prog->revision);
    prog.param("cross_domain_copies", [](const Program& self) { return self.view().crossDomainCopies; })
        .unit("count")
        .watch(prog->revision);

    prog.table("parts", [](const Program& self) -> const std::vector<Compute::PartRow>& { return self.view().parts; })
        .stamp([](const Program& self) { return self.view().partsStamp; })
        .column("part", &Compute::PartRow::part)
        .column("rows", &Compute::PartRow::rows);

    prog.table("data", [](const Program& self) -> const std::vector<Compute::DataRow>& { return self.view().data; })
        .stamp([](const Program& self) { return self.view().dataStamp; })
        .column("name", &Compute::DataRow::name)
        .column("kind", &Compute::DataRow::kind)
        .column("type", &Compute::DataRow::type)
        .column("part", &Compute::DataRow::part)
        .column("access", &Compute::DataRow::access)
        .column("bytes", &Compute::DataRow::bytes)
        .column("device", &Compute::DataRow::device)
        .column("resident", &Compute::DataRow::resident)
        .column("buffers", &Compute::DataRow::buffers)
        .column("in_use", &Compute::DataRow::inUse)
        .column("max_buffers", &Compute::DataRow::maxBuffers,
                [](Program& self, size_t row, int64_t v) { self.setMaxBuffers(row, v); })
        .column("mem_bytes", &Compute::DataRow::memBytes);

    prog.table("functions",
               [](const Program& self) -> const std::vector<Compute::OpRow>& { return self.view().functions; })
        .stamp([](const Program& self) { return self.view().functionsStamp; })
        .column("id", &Compute::OpRow::id)
        .column("kind", &Compute::OpRow::kind)
        .column("path", &Compute::OpRow::path)
        .column("part", &Compute::OpRow::part)
        .column("rows", &Compute::OpRow::rows)
        .column("device", &Compute::OpRow::device)
        .column("backend", &Compute::OpRow::backend)
        .column("variant", &Compute::OpRow::variant)
        .column("start_us", &Compute::OpRow::startUs)
        .column("end_us", &Compute::OpRow::endUs)
        .column("dur_us", &Compute::OpRow::durUs);

    prog.table("edges", [](const Program& self) -> const std::vector<Compute::EdgeRow>& { return self.view().edges; })
        .stamp([](const Program& self) { return self.view().edgesStamp; })
        .column("from", &Compute::EdgeRow::from)
        .column("to", &Compute::EdgeRow::to)
        .column("resource", &Compute::EdgeRow::resource)
        .column("part", &Compute::EdgeRow::part)
        .column("bytes", &Compute::EdgeRow::bytes)
        .column("cross_domain", &Compute::EdgeRow::crossDomain);
    return prog;
}

void syncProgramNodes(const TreeControl& control, const TreeView& tree, NodeId branch,
                      const std::vector<Compute::ProgramViewSnapshot>& programs) {
    std::set<std::string> wanted;
    for (const auto& p : programs) wanted.insert(p.nodeName);

    std::set<std::string> present;
    std::vector<NodeId> obsolete;
    for (const NodeId child : tree.children(branch)) {
        if (!control.resolve<Program>(child)) continue;
        const std::string name{tree.name(child)};
        if (wanted.contains(name))
            present.insert(name);
        else
            obsolete.push_back(child);
    }
    for (const NodeId id : obsolete) control.remove(id);
    for (const auto& p : programs)
        if (!present.contains(p.nodeName)) control.add(branch, "Compute::Program", p.nodeName);
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<Compute::PolicyAPI, composeManualPolicy>("Manual");
    pkg.impl<Compute::PolicyAPI, composeHeftPolicy>("HEFT");
    pkg.impl<composeProgram>("Program");
}

extern "C" void compose(Lattice::NodeBuild root) {
    auto manager = root.construct<Compute::Manager, Compute::ComputeAPI>().share();
    root.addSlot<Compute::PolicyAPI>("policy");

    manager.service(&Compute::Manager::run, &Compute::Manager::requestStop);
    manager.onMaintain([control = root.control(), tree = root.tree(), branch = root.id()](Compute::Manager& self) {
        self.maintain();
        syncProgramNodes(control, tree, branch, self.tables().programs);
    });
    manager.onRetire(&Compute::Manager::close);

    manager.param("timings", &Compute::Manager::timings).setter([](Compute::Manager& self, bool v) -> ParamResult {
        self.setTimings(v);
        return {};
    });
    manager
        .param("programs_count", [](const Compute::Manager& self) { return static_cast<int64_t>(self.programCount()); })
        .unit("count")
        .watch(manager->programsRevision());

    manager
        .table("devices",
               [](const Compute::Manager& self) -> const std::vector<Compute::DeviceInfo>& {
                   return self.tables().devices;
               })
        .stamp([](const Compute::Manager& self) { return self.tables().devicesStamp; })
        .column("id", &Compute::DeviceInfo::id)
        .column("backend", &Compute::DeviceInfo::backend)
        .column("host", &Compute::DeviceInfo::host);

    manager
        .table("kernels",
               [](const Compute::Manager& self) -> const std::vector<Compute::KernelInfo>& {
                   return self.tables().kernels;
               })
        .stamp([](const Compute::Manager& self) { return self.tables().kernelsStamp; })
        .column("function", &Compute::KernelInfo::opKey)
        .column("backend", &Compute::KernelInfo::backend)
        .column("variant", &Compute::KernelInfo::variant)
        .column("priority", &Compute::KernelInfo::priority);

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
