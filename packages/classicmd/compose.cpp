#include <Lattice/Composition.hpp>
#include <string>

#include <boundaries-cpu/Register.hpp>
#include <boundaries-wgpu/Register.hpp>
#include <boundaries/Domain.hpp>
#include <boundaries/WallLaws.hpp>
#include <classicmd/Simulation.hpp>
#include <compute/ComputeAPI.hpp>
#include <data-cpu/TableView.hpp>
#include <data/Publication.hpp>
#include <forcefields-cpu/Register.hpp>
#include <forcefields-wgpu/Register.hpp>
#include <forcefields/Pairs.hpp>
#include <geometry/ShapeNode.hpp>
#include <geometry/ShapeSource.hpp>
#include <integrators-cpu/Register.hpp>
#include <integrators-wgpu/Register.hpp>
#include <integrators/Schemes.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSink.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "ClassicMD",
    .name = "Classical Molecular Dynamics",
    .description = "Classical molecular dynamics simulation: atoms, vessel boundaries, force fields, integrators",
    .author = "ElectroZybr",
    .license = "GPL-3.0-only",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Nodes", .min = {1, 0, 0}}, {.id = "Compute", .min = {1, 0, 0}}},
    .autoStart = false,
};

namespace {

constexpr size_t InitialCapacity = 1024;
constexpr size_t PartSlots = 2;

void registerKernels(Compute::KernelRegistry& registry) {
    Integrators::Cpu::registerKernels(registry);
    Integrators::Wgpu::registerKernels(registry);
    Boundaries::Cpu::registerKernels(registry);
    Boundaries::Wgpu::registerKernels(registry);
    ForceFields::Cpu::registerKernels(registry);
    ForceFields::Wgpu::registerKernels(registry);
}

template<class Scheme>
auto composeIntegrator(Lattice::NodeBuild& slot) {
    auto scheme = slot.construct<Scheme, ParticleDynamics::IntegratorAPI>();
    auto sim = slot.owner<ClassicMD::Simulation>();
    scheme.onRetire([simPtr = sim.get(), alive = sim ? sim->aliveToken() : std::weak_ptr<int>{}](Scheme&) {
        if (!alive.expired()) simPtr->clearProgram();
    });
    scheme.param("dt", &Scheme::stepDt)
        .setter([](Scheme& self, float v) -> Lattice::ParamResult {
            self.setDt(v);
            return {};
        })
        .range(1e-6f, 0.1f);
    return scheme;
}

void composeSpace(Lattice::NodeBuild& root, ClassicMD::Simulation* sim, std::weak_ptr<int> simAlive) {
    auto spaceBranch = root.branch("space");
    auto space = spaceBranch
                     .construct<Boundaries::Domain, Geometry::ShapeSourceAPI>(*Geometry::parseShape("cube(100)"),
                                                                              std::string("cube(100)"))
                     .share();
    space.param("periodic", &Boundaries::Domain::periodic)
        .setter([sim, simAlive](Boundaries::Domain& self, glm::vec3 v) -> Lattice::ParamResult {
            const auto wasPeriodic = self.space().periodic();
            if (auto r = self.setPeriodic(v); !r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
            if (self.space().periodic() != wasPeriodic && !simAlive.expired()) sim->rebuildProgram();
            return {};
        });
    space.onMaintain([sim, simAlive](Boundaries::Domain& self) {
        if (!self.hasShapeNodes()) return;
        const auto wasPeriodic = self.space().periodic();
        try {
            if (self.syncShapeNodes() && self.space().periodic() != wasPeriodic && !simAlive.expired())
                sim->rebuildProgram();
        } catch (const Lattice::ExceptionBase&) {}
    });

    auto laws = spaceBranch.emplace<Boundaries::WallLaws, Compute::FunctionSourceAPI>("laws", space);
    laws.onRetire([sim, simAlive](Boundaries::WallLaws&) {
        if (!simAlive.expired()) sim->clearProgram();
    });
    laws.param("law", &Boundaries::WallLaws::law)
        .setter([sim, simAlive](Boundaries::WallLaws& self, const std::string& v) -> Lattice::ParamResult {
            const std::string prev = self.law;
            auto r = self.setLaw(v);
            if (!r) return Lattice::reject(Lattice::ParamError::Invalid, r.error());
            if (self.law != prev && !simAlive.expired()) sim->rebuildProgram();
            return {};
        })
        .choices(
            {Boundaries::WallLaws::LawNames[0], Boundaries::WallLaws::LawNames[1], Boundaries::WallLaws::LawNames[2]});
    laws.param("restitution", &Boundaries::WallLaws::restitution)
        .setter([](Boundaries::WallLaws& self, float v) -> Lattice::ParamResult {
            self.setRestitution(v);
            return {};
        })
        .range(0.0f, 1.0f)
        .unit("ratio");
    laws.param("stiffness", &Boundaries::WallLaws::stiffness)
        .setter([](Boundaries::WallLaws& self, float v) -> Lattice::ParamResult {
            self.setStiffness(v);
            return {};
        })
        .range(1e-3f, 1e6f);
    laws.param("range", &Boundaries::WallLaws::range)
        .setter([](Boundaries::WallLaws& self, float v) -> Lattice::ParamResult {
            self.setRange(v);
            return {};
        })
        .range(1e-3f, 10.0f);
    laws.param("exponent", &Boundaries::WallLaws::exponent)
        .setter([](Boundaries::WallLaws& self, float v) -> Lattice::ParamResult {
            self.setExponent(v);
            return {};
        })
        .range(1.0f, 12.0f);
}

void composeForcesAndIntegrator(Lattice::NodeBuild& root, ClassicMD::Simulation* sim, std::weak_ptr<int> simAlive) {
    auto interactions = root.branch("interactions");
    auto lj = interactions.emplace<ForceFields::LennardJonesForce, Compute::FunctionSourceAPI>("lj");
    lj.onRetire([sim, simAlive = std::move(simAlive)](ForceFields::LennardJonesForce&) {
        if (!simAlive.expired()) sim->clearProgram();
    });
    lj.param("cutoff_ratio", &ForceFields::LennardJonesForce::cutoffRatio)
        .setter([](ForceFields::LennardJonesForce& self, float v) -> Lattice::ParamResult {
            self.setCutoffRatio(v);
            return {};
        })
        .range(1.0f, 10.0f);
    root.addSlot<ParticleDynamics::IntegratorAPI>("integrator");
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<ParticleDynamics::IntegratorAPI, composeIntegrator<Integrators::Verlet>>("Verlet");
    pkg.impl<ParticleDynamics::IntegratorAPI, composeIntegrator<Integrators::Kdk>>("KDK");
}

extern "C" void compose(Lattice::NodeBuild root) {
    auto compute = root.mount<Compute::ComputeAPI>();
    auto host = root.mount<Machine::CpuDevice>();
    registerKernels(*compute);

    auto atoms =
        root.emplace<ClassicMD::Atoms>("atoms", Data::Table::Shape{.parts = PartSlots, .capacity = InitialCapacity});
    auto atomsView = std::make_shared<Data::Cpu::TableView>(atoms->parts(), host->memory());
    atoms.table("rows", atomsView);
    atoms.onMaintain([atomsView](ClassicMD::Atoms&) { atomsView->trim(); });
    atoms.onRetire([atomsView](ClassicMD::Atoms& self) {
        atomsView->close();
        self.parts().close();
    });
    atoms.readyToDestroy(
        [atomsView](const ClassicMD::Atoms& self) { return atomsView->idle() && self.parts().idle(); });

    auto sim = root.construct<ClassicMD::Simulation, Data::PublishedSource, ParticleDynamics::ParticleSinkAPI>(
                       compute, host->memory(), std::string(root.name()) + "/step", *atoms)
                   .share<Data::PublishedSource, ParticleDynamics::ParticleSinkAPI>();
    composeSpace(root, sim.get(), sim->aliveToken());
    composeForcesAndIntegrator(root, sim.get(), sim->aliveToken());
    sim.service(&ClassicMD::Simulation::run, &ClassicMD::Simulation::requestStop);
    sim.onRetire(&ClassicMD::Simulation::close);
    sim.readyToDestroy(&ClassicMD::Simulation::idle);
    sim.param("steps", &ClassicMD::Simulation::steps).unit("count").watch(sim->revision);
    sim.param("sim_time", &ClassicMD::Simulation::simTime).watch(sim->revision);
    sim.param("paused", &ClassicMD::Simulation::paused)
        .setter([](ClassicMD::Simulation& self, bool v) -> Lattice::ParamResult {
            self.setPaused(v);
            return {};
        });
    sim.param("unlimited", &ClassicMD::Simulation::unlimited)
        .setter([](ClassicMD::Simulation& self, bool v) -> Lattice::ParamResult {
            self.setUnlimited(v);
            return {};
        });
    sim.param("rate", &ClassicMD::Simulation::rateHz)
        .setter([](ClassicMD::Simulation& self, double v) -> Lattice::ParamResult {
            if (!(v > 0.0)) return Lattice::reject(Lattice::ParamError::Range, "rate must be positive");
            self.setRate(v);
            return {};
        })
        .range(0.1, 10000.0)
        .unit("Hz");
    sim.action("clear", &ClassicMD::Simulation::clearParticles);
    using Entry = ClassicMD::AtomData::Entry;
    auto writeCol = []<class V>(V Entry::* member) {
        return [member](ClassicMD::Simulation& self, size_t row, const V& v) {
            self.editAtomData([&](ClassicMD::AtomData& d) { d.set(row, member, v); });
        };
    };
    sim.table("AtomData", [](const ClassicMD::Simulation& self) -> const auto& { return self.atomData().entries(); })
        .stamp([](const ClassicMD::Simulation& self) { return self.atomData().stamp(); })
        .resize([](ClassicMD::Simulation& self, size_t n) {
            self.editAtomData([n](ClassicMD::AtomData& d) { d.resize(n); });
        })
        .findRow([](const ClassicMD::Simulation& self, std::string_view k) { return self.atomData().findRow(k); })
        .column("Element", &Entry::element,
                [](ClassicMD::Simulation& self, size_t row, const std::string& v) {
                    self.editAtomData([&](ClassicMD::AtomData& d) { d.setElement(row, v); });
                })
        .column("Mass", &Entry::mass, writeCol(&Entry::mass))
        .column("Valence", &Entry::valence, writeCol(&Entry::valence))
        .column("ljA0", &Entry::ljA0, writeCol(&Entry::ljA0))
        .column("ljEps", &Entry::ljEps, writeCol(&Entry::ljEps))
        .column("Color", &Entry::color, writeCol(&Entry::color))
        .column("Radius", &Entry::radius, writeCol(&Entry::radius));
    sim.action("run",
               [](ClassicMD::Simulation& self, Lattice::ActionContext& context, uint64_t steps) {
                   context.present(self.runSteps(steps));
               },
               {"steps"});
}

extern "C" void configure(Lattice::NodeConfigure root) {
    auto* sim = root.self<ClassicMD::Simulation>();
    if (!sim) return;
    std::vector<Transfer::DomainAPI*> serveDomains;
    for (auto* gpu : root.candidates<Machine::GpuDevice>()) serveDomains.push_back(&gpu->memory());
    sim->setServeDomains(std::move(serveDomains));
    for (auto [domain, spaceNode] : root.childNodes<Boundaries::Domain>()) {
        try {
            domain->setShapeNodes(spaceNode.children<Geometry::ShapeNodeAPI>());
        } catch (const Lattice::ExceptionBase&) {}
    }
    const auto integrators = root.collect<ParticleDynamics::IntegratorAPI>();
    const auto atomsList = root.collect<ClassicMD::Atoms>();
    if (integrators.size() != 1 || atomsList.size() != 1) {
        sim->clearProgram();
        return;
    }
    sim->configure(integrators.front(), &atomsList.front()->parts(), root.collect<Compute::FunctionSourceAPI>());
}
