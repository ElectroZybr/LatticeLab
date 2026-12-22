#include <Lattice/Composition.hpp>
#include <algorithm>
#include <atomic>
#include <boundariescpu/BoundaryPublisher.hpp>
#include <boundariescpu/Domain.hpp>
#include <boundariescpu/Stages.hpp>
#include <boundariescpu/WallLaws.hpp>
#include <boundarieswgpu/Stages.hpp>
#include <classicmd/AtomData.hpp>
#include <classicmd/Atoms.hpp>
#include <classicmd/FillRegion.hpp>
#include <data/Publication.hpp>
#include <forcefieldscpu/Stages.hpp>
#include <forcefieldswgpu/Stages.hpp>
#include <geometry/ShapeSource.hpp>
#include <integrators/Stages.hpp>
#include <integratorswgpu/Stages.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <optional>
#include <parallel/ProgramTables.hpp>
#include <parallelwgpu/Program.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <set>
#include <stdexcept>
#include <tasks/Loop.hpp>
#include <tasks/Queue.hpp>
#include <tasks/Team.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "ClassicMD",
    .name = "Classical Molecular Dynamics",
    .description = "Classical molecular dynamics simulation: atoms, vessel boundaries, force fields, integrators",
    .author = "ElectroZybr",
    .license = "GPL-3.0-only",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Nodes", .min = {1, 0, 0}}},
    .autoStart = false,
};

namespace {

// Временно, до генераторов: общее число атомов; число частей — по слотам устройств (1 часть на устройство).
constexpr size_t AtomCount = 1000;

using Boundaries::Cpu::Domain;
using Boundaries::Cpu::WallLaws;
using Lattice::ObjectBuild;
using Lattice::Pipeline;
using Lattice::PipelineAPI;
using Lattice::Ref;
using Queue = ObjectBuild<Tasks::Queue>;

template<class Model, class CpuKernel, class GpuKernel, class... Args>
auto composeStage(Lattice::NodeBuild stage, const Ref<ClassicMD::Atoms>& atoms, const Ref<Tasks::Queue>& commands,
                  Machine::GpuDevice* gpu, Args&&... args) {
    auto model = stage.construct<Model, Parallel::StageModelAPI, Parallel::Part>(std::forward<Args>(args)...);
    model.executeOn(commands);
    stage.emplace<CpuKernel, Parallel::Cpu::KernelAPI>("cpu", model, atoms);
    if (gpu) stage.emplace<GpuKernel, Parallel::Wgpu::KernelAPI>("gpu", model, atoms, gpu->device());
    return model;
}

template<class First, class FirstCpu, class FirstGpu, class Second, class SecondCpu, class SecondGpu>
auto composeIntegrator(Lattice::NodeBuild& slot, std::string_view first, std::string_view second) {
    auto scheme = slot.construct<Integrators::Scheme, ParticleDynamics::IntegratorAPI>();
    const auto commands = slot.require<Tasks::Queue>("commands");
    const auto atoms = slot.require<ClassicMD::Atoms>("atoms");
    auto* gpu = slot.tryMount<Machine::GpuDevice>().get();
    scheme.executeOn(commands);
    scheme->dt = ForceFields::Pairs::StableStep;
    scheme.param("dt", &Integrators::Scheme::dt).range(1e-6f, 0.1f);
    composeStage<First, FirstCpu, FirstGpu>(slot.branch(first), atoms, commands, gpu, scheme->dt);
    slot.emplace<Parallel::Body, Parallel::Part>("body", slot.mount<Parallel::Sequence>());
    composeStage<Second, SecondCpu, SecondGpu>(slot.branch(second), atoms, commands, gpu, scheme->dt);
    return scheme;
}

auto composeVerlet(Lattice::NodeBuild& slot) {
    return composeIntegrator<Integrators::VerletPredict, Integrators::Cpu::VerletPredict,
                             Integrators::Wgpu::VerletPredict, Integrators::VerletCorrect,
                             Integrators::Cpu::VerletCorrect, Integrators::Wgpu::VerletCorrect>(slot, "predict",
                                                                                                "correct");
}

auto composeKdk(Lattice::NodeBuild& slot) {
    return composeIntegrator<Integrators::KdkKickDrift, Integrators::Cpu::KdkKickDrift, Integrators::Wgpu::KdkKickDrift,
                             Integrators::KdkKick, Integrators::Cpu::KdkKick, Integrators::Wgpu::KdkKick>(slot, "drift",
                                                                                                          "kick");
}

auto composeThreads(Lattice::NodeBuild& root, Machine::CpuDevice& host, const Queue& commands) {
    auto threads = root.emplace<Tasks::Team>("threads", host.pool());
    threads.executeOn(commands);
    threads.param("workers", &Tasks::Team::workers).range(0u, uint32_t(host.pool().threads())).unit("count");
    threads.param("grain", &Tasks::Team::grain).range(1u, 1u << 24).unit("count");
    return threads;
}

auto composeSpace(Lattice::NodeBuild region, const Queue& commands) {
    auto space = region.construct<Domain>();
    space.executeOn(commands);
    space.param("shape", &Domain::shape).setter([](Domain& self, const std::string& text) -> Lattice::ParamResult {
        auto result = self.setShapeText(text);
        if (result) return {};
        auto& error = result.error();
        return Lattice::reject(Lattice::ParamError::Invalid, error.message, error.begin, error.end,
                               std::move(error.expected));
    });
    auto laws = region.emplace<WallLaws>("laws", space);
    laws.executeOn(commands);
    laws.param("law", &WallLaws::law)
        .setter([](WallLaws& self, const std::string& value) -> Lattice::ParamResult {
            auto result = self.setLaw(value);
            return result ? Lattice::ParamResult{} : Lattice::reject(Lattice::ParamError::Invalid, result.error());
        })
        .choices({WallLaws::LawNames[0], WallLaws::LawNames[1], WallLaws::LawNames[2]});
    laws.param("restitution", &WallLaws::restitution).range(0.0f, 1.0f).unit("ratio");
    laws.param("stiffness", &WallLaws::stiffness).range(1e-3f, 1e6f);
    laws.param("range", &WallLaws::range).range(1e-3f, 10.0f);
    laws.param("exponent", &WallLaws::exponent).range(1.0f, 12.0f);
    return std::pair{std::move(space), std::move(laws)};
}

auto composeInteractions(Lattice::NodeBuild interactions, const ObjectBuild<ClassicMD::Atoms>& atoms,
                         const ObjectBuild<Domain>& space, const ObjectBuild<WallLaws>& laws, const Queue& commands,
                         Machine::GpuDevice* gpu) {
    auto boundary = interactions.branch("boundary");
    composeStage<Boundaries::Wrap, Boundaries::Cpu::Wrap, Boundaries::Wgpu::Wrap>(boundary.branch("wrap"), atoms.ref(),
                                                                                  commands.ref(), gpu, space->space());
    composeStage<Boundaries::WallConstraint, Boundaries::Cpu::WallConstraint, Boundaries::Wgpu::WallConstraint>(
        boundary.branch("walls"), atoms.ref(), commands.ref(), gpu, laws);
    auto forces = interactions.branch("forces");
    composeStage<Boundaries::WallForce, Boundaries::Cpu::WallForce, Boundaries::Wgpu::WallForce>(
        forces.branch("walls"), atoms.ref(), commands.ref(), gpu, laws);
    auto pairs = composeStage<ForceFields::Pairs, ForceFields::Cpu::Pairs, ForceFields::Wgpu::Pairs>(
        forces.branch("lj"), atoms.ref(), commands.ref(), gpu, space->space());
    pairs.param("epsilon", pairs->potential.epsilon).range(0.0f, 1e3f);
    pairs.param("sigma", pairs->potential.sigma).range(1e-3f, 10.0f);
    pairs.param("cutoff", pairs->potential.cutoff).range(1e-3f, 30.0f);
    return interactions.construct<Parallel::Sequence>();
}

auto composeStep(Lattice::NodeBuild step, Machine::CpuDevice& host, Machine::GpuDevice* gpu,
                 const ObjectBuild<ClassicMD::Atoms>& atoms, Data::Table& atomDataTable,
                 const ObjectBuild<Domain>& space, const ObjectBuild<WallLaws>& laws,
                 const ObjectBuild<Tasks::Team>& threads, const Queue& commands) {
    auto body = composeInteractions(step.branch("interactions"), atoms, space, laws, commands, gpu);
    step.focus<Parallel::Sequence>().set(body.ref());
    step.addSlot<ParticleDynamics::IntegratorAPI>("integrator");
    auto publish = step.branch("publish");
    auto particles =
        publish
            .emplace<ParticleDynamics::ParticleSource<ClassicMD::DataId>, ParticleDynamics::ParticleSourceAPI,
                     Data::PublishedSource, PipelineAPI>("particles", atoms, &atomDataTable)
            .share();
    particles.executeOn(commands);
    publish
        .emplace<Boundaries::Cpu::BoundaryPublisher, Boundaries::BoundarySourceAPI, Geometry::ShapeSourceAPI,
                 PipelineAPI>("boundaries", space, host.memory().provider())
        .share()
        .executeOn(commands);
    publish.construct<Pipeline, PipelineAPI>();

    std::vector<std::string> allowedDevices{"cpu0"};
    if (gpu) allowedDevices.emplace_back("gpu0");
    auto placement = step.emplace<Parallel::PlacementTable>("placement", std::move(allowedDevices));
    placement.executeOn(commands);
    placement.table("rules", &Parallel::PlacementTable::entriesUnlocked)
        .lock(&Parallel::PlacementTable::lock)
        .stamp(&Parallel::PlacementTable::stampUnlocked)
        .resize(&Parallel::PlacementTable::resizeUnlocked)
        .column("stage", &Parallel::PlacementRule::stage, &Parallel::PlacementTable::setStageUnlocked)
        .column("parts", &Parallel::PlacementRule::parts, &Parallel::PlacementTable::setPartsUnlocked)
        .column("device", &Parallel::PlacementRule::device, &Parallel::PlacementTable::setDeviceUnlocked);

    auto programTable = step.emplace<Parallel::ProgramTable>("program");
    programTable.executeOn(commands);
    programTable.table("instructions", &Parallel::ProgramTable::entriesUnlocked)
        .lock(&Parallel::ProgramTable::lock)
        .stamp(&Parallel::ProgramTable::stampUnlocked)
        .column("id", &Parallel::ProgramRow::id)
        .column("kind", &Parallel::ProgramRow::kind)
        .column("stage", &Parallel::ProgramRow::stage)
        .column("part", &Parallel::ProgramRow::part)
        .column("device", &Parallel::ProgramRow::device)
        .column("inputs", &Parallel::ProgramRow::inputs)
        .column("outputs", &Parallel::ProgramRow::outputs)
        .column("after", &Parallel::ProgramRow::after)
        .column("us", &Parallel::ProgramRow::us);

    std::optional<Parallel::Hybrid::GpuTarget> gpuTarget;
    if (gpu) gpuTarget.emplace(Parallel::Hybrid::GpuTarget{gpu->device(), gpu->memory()});
    auto program = step.construct<Parallel::Hybrid::Program, PipelineAPI, Parallel::SchedulableAPI>(
                           atoms->parts(), host.memory(), threads, std::move(gpuTarget), placement.operator->(),
                           programTable.operator->())
                       .share();
    program->setRebalancer([atomsPtr = atoms.operator->(), &hostMemory = host.memory(), gpu,
                            slots = atoms->parts().count()](std::span<const Parallel::PlacementRule> rules,
                                                            std::span<const std::string> stageNames) {
        const auto targetParts = Parallel::activeParts(rules, stageNames, slots);
        const auto serve = [&] {
            if (gpu) gpu->memory().serve();
        };
        if (ClassicMD::rebalanceParts(*atomsPtr, hostMemory, targetParts, serve)) atomsPtr->notifyEdited();
    });
    program.executeOn(commands);
    program.onRetire(&Parallel::Hybrid::Program::cancel);
    return program;
}

class Simulation final {
public:
    Simulation(Lattice::PipelineAPI& step, Tasks::Queue& commands, std::shared_ptr<ClassicMD::AtomData> atomData)
        : loop_(step, commands, std::chrono::milliseconds(16), [this] { onStep(); }), atomData_(std::move(atomData)) {}

    Simulation(const Simulation&) = delete;
    Simulation& operator=(const Simulation&) = delete;

    void run() { loop_.run(); }
    void requestStop() { loop_.requestStop(); }
    const Async::Job& runSteps(uint64_t count) { return loop_.runSteps(count); }

    Lattice::Revision revision;

    void setDtSource(const float* dt) noexcept { dt_.store(dt, std::memory_order_release); }
    int64_t steps() const noexcept { return static_cast<int64_t>(loop_.steps()); }
    double simTime() const noexcept { return simTime_.load(std::memory_order_acquire); }
    ClassicMD::AtomData& atomData() noexcept { return *atomData_; }

private:
    void onStep() {
        if (const float* dt = dt_.load(std::memory_order_acquire)) {
            const double next = simTime_.load(std::memory_order_relaxed) + static_cast<double>(*dt);
            simTime_.store(next, std::memory_order_release);
        }
        revision.bump();
    }

    Tasks::Loop loop_;
    std::shared_ptr<ClassicMD::AtomData> atomData_;
    std::atomic<double> simTime_{0.0};
    std::atomic<const float*> dt_{nullptr};
};

void composeLoop(Lattice::NodeBuild& root, const ObjectBuild<Parallel::Hybrid::Program>& step, const Queue& commands,
                 std::shared_ptr<ClassicMD::AtomData> atomData) {
    auto sim = root.construct<Simulation>(step, commands, std::move(atomData));
    sim.executeOn(commands);
    sim.service(&Simulation::run, &Simulation::requestStop);
    sim.param("steps", &Simulation::steps).unit("count").watch(sim->revision);
    sim.param("sim_time", &Simulation::simTime).watch(sim->revision);
    sim.table("AtomData", sim->atomData())
        .rows(&ClassicMD::AtomData::rows)
        .stamp(&ClassicMD::AtomData::stamp)
        .resize(&ClassicMD::AtomData::resize)
        .findRow(&ClassicMD::AtomData::findRow)
        .column("Element", &ClassicMD::AtomData::elementText, &ClassicMD::AtomData::setElement)
        .column("Mass", &ClassicMD::AtomData::at<ClassicMD::Mass>, &ClassicMD::AtomData::setMass)
        .column("Valence", &ClassicMD::AtomData::at<ClassicMD::Valence>, &ClassicMD::AtomData::setValence)
        .column("Color", &ClassicMD::AtomData::at<ClassicMD::Color>, &ClassicMD::AtomData::setColor)
        .column("Radius", &ClassicMD::AtomData::at<ClassicMD::Radius>, &ClassicMD::AtomData::setRadius);
    sim.action("run",
               [](Simulation& self, Lattice::ActionContext& context, uint64_t steps) {
                   context.present(self.runSteps(steps));
               },
               {"steps"});
}

// The stages of a subtree in tree order; a body takes the stages of its subprogram in its place.
void appendStages(const Lattice::NodeConfigure& from, const Lattice::NodeConfigure& root,
                  std::vector<Parallel::Hybrid::Stage>& stages, int depth = 0) {
    if (depth > 16) throw std::runtime_error("a body of the step calls itself");
    std::set<Lattice::NodeId> nestedSubprogramParts;
    for (const auto& [seq, seqNode] : from.collectNodes<Parallel::Sequence>()) {
        (void)seq;
        for (const auto& [nestedPart, nestedNode] : seqNode.collectNodes<Parallel::Part>()) {
            (void)nestedPart;
            nestedSubprogramParts.insert(nestedNode.id());
        }
    }
    for (const auto& [part, node] : from.collectNodes<Parallel::Part>()) {
        if (nestedSubprogramParts.contains(node.id())) continue;
        if (const auto* body = dynamic_cast<const Parallel::Body*>(part)) {
            for (const auto& subprogram : root.collectNodes<Parallel::Sequence>())
                if (subprogram.object == &body->body) appendStages(subprogram.node, root, stages, depth + 1);
        } else if (auto* model = dynamic_cast<Parallel::StageModelAPI*>(part)) {
            const std::string name =
                model->stageName().empty() ? std::string(node.name()) : std::string(model->stageName());
            const auto cpuKernels = node.children<Parallel::Cpu::KernelAPI>();
            const auto gpuKernels = node.children<Parallel::Wgpu::KernelAPI>();
            if (cpuKernels.size() > 1)
                throw Lattice::Exception<Parallel::Hybrid::Program>("Stage '{}' has {} CPU kernels; expected at most 1",
                                                                    name, cpuKernels.size());
            if (gpuKernels.size() > 1)
                throw Lattice::Exception<Parallel::Hybrid::Program>("Stage '{}' has {} GPU kernels; expected at most 1",
                                                                    name, gpuKernels.size());
            stages.push_back({.name = name,
                              .model = model,
                              .cpu = cpuKernels.empty() ? nullptr : cpuKernels.front(),
                              .gpu = gpuKernels.empty() ? nullptr : gpuKernels.front(),
                              .opaque = nullptr,
                              .barrierReads = {}});
        }
    }
}

void configureProgram(const Lattice::NodeConfigure& root) {
    for (auto [program, node] : root.collectNodes<Parallel::Hybrid::Program>()) {
        std::vector<Parallel::Hybrid::Stage> stages;
        appendStages(node, root, stages);
        std::vector<Parallel::Name> publishReads;
        for (auto* childPipeline : node.collect<PipelineAPI>()) {
            const auto* stageReader = dynamic_cast<const Parallel::StageAPI*>(childPipeline);
            if (!stageReader) continue;
            for (const auto& name : stageReader->access().reads)
                if (std::ranges::find(publishReads, name.field, &Parallel::Name::field) == publishReads.end())
                    publishReads.push_back(name);
        }
        for (auto* opaque : node.children<PipelineAPI>())
            stages.push_back({.name = "publish",
                              .model = nullptr,
                              .cpu = nullptr,
                              .gpu = nullptr,
                              .opaque = opaque,
                              .barrierReads = {},
                              .publishReads = publishReads});
        program->setStages(std::move(stages));
    }
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<ParticleDynamics::IntegratorAPI, composeVerlet>("Verlet");
    pkg.impl<ParticleDynamics::IntegratorAPI, composeKdk>("KDK");
}

extern "C" void compose(Lattice::NodeBuild root) {
    auto commands = root.emplace<Tasks::Queue>("commands");
    auto host = root.mount<Machine::CpuDevice>();
    auto* gpu = root.tryMount<Machine::GpuDevice>().get();
    auto threads = composeThreads(root, *host, commands);
    auto atomData = std::make_shared<ClassicMD::AtomData>(host->memory());
    const size_t deviceSlots = gpu ? 2u : 1u;
    auto atoms =
        root.emplace<ClassicMD::Atoms>("atoms", Data::Table::Shape{.parts = deviceSlots, .capacity = AtomCount});
    atoms.executeOn(commands);
    auto [space, laws] = composeSpace(root.branch("space"), commands);
    // Временно, до генераторов: атомы не ближе размера атома (σ 0.2) друг к другу.
    ClassicMD::fillRegion(*atoms, host->memory(), *space, AtomCount, 0.05f, 1.0f, 0.2f, 1, /*activeParts=*/1);
    auto step = composeStep(root.branch("step"), *host, gpu, atoms, atomData->table(), space, laws, threads, commands);
    composeLoop(root, step, commands, std::move(atomData));
}

extern "C" void configure(Lattice::NodeConfigure root) {
    Lattice::configurePipelines(root);
    configureProgram(root);
    const auto schemes = root.collect<Integrators::Scheme>();
    const float* dt = schemes.size() == 1 ? &schemes.front()->dt : nullptr;
    if (auto* sim = root.self<Simulation>()) sim->setDtSource(dt);
    const auto sources = root.collect<ParticleDynamics::ParticleSource<ClassicMD::DataId>>();
    auto* publisher = sources.size() == 1 ? sources.front() : nullptr;
    for (auto* atoms : root.collect<ClassicMD::Atoms>())
        atoms->setOnEdited(publisher ? std::function<void()>{[publisher] { publisher->run(); }}
                                     : std::function<void()>{});
}
