#include <Lattice/Composition.hpp>
#include <boundariescpu/BoundaryPublisher.hpp>
#include <boundariescpu/Domain.hpp>
#include <boundariescpu/Stages.hpp>
#include <boundariescpu/WallLaws.hpp>
#include <classicmd/AtomData.hpp>
#include <classicmd/Atoms.hpp>
#include <classicmd/FillRegion.hpp>
#include <expected>
#include <stdexcept>
#include <forcefieldscpu/Stages.hpp>
#include <integrators/Stages.hpp>
#include <machine/CpuDevice.hpp>
#include <parallelcpu/Executor.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <tasks/Loop.hpp>
#include <tasks/Queue.hpp>
#include <tasks/Team.hpp>
#include <type_traits>

namespace {

// Временно, до генераторов: столько атомов в стольких частях.
constexpr size_t AtomCount = 1000, Parts = 4;

using Boundaries::Cpu::Domain;
using Boundaries::Cpu::WallLaws;
using Lattice::ObjectBuild;
using Lattice::Pipeline;
using Lattice::PipelineAPI;
using Lattice::Ref;
using Queue = ObjectBuild<Tasks::Queue>;

Lattice::ParamResult refusal(const std::string& message) {
    return Lattice::reject(Lattice::ParamError::Invalid, message);
}
Lattice::ParamResult refusal(Boundaries::ShapeError& error) {
    return Lattice::reject(Lattice::ParamError::Invalid, error.message, error.begin, error.end,
                           std::move(error.expected));
}

// A setter method as a param setter: its refusal (std::expected) becomes the param's.
template<class T, class R, class V>
auto checked(R (T::*set)(V)) {
    return [set](T& self, const std::remove_cvref_t<V>& value) -> Lattice::ParamResult {
        if constexpr (std::is_void_v<R>) {
            (self.*set)(value);
            return {};
        } else {
            auto result = (self.*set)(value);
            return result ? Lattice::ParamResult{} : refusal(result.error());
        }
    };
}

// A stage of the step: a node whose object is the model, its kernel on the CPU below it.
template<class Model, class Kernel, class... Args>
auto composeStage(NodeBuild stage, const Ref<ClassicMD::Atoms>& atoms, const Ref<Tasks::Queue>& commands,
                  Args&&... args) {
    auto model = stage.construct<Model, Parallel::StageModelAPI, Parallel::Part>(std::forward<Args>(args)...);
    model.executeOn(commands);
    stage.emplace<Kernel, Parallel::Cpu::KernelAPI>("cpu", model, atoms);
    return model;
}

// The scheme on the slot of the step wraps the body of the step: its first half, the body the
// context gives (the scheme does not know what it wraps), its second half.
template<class First, class FirstCpu, class Second, class SecondCpu>
auto composeIntegrator(NodeBuild& slot, std::string_view first, std::string_view second) {
    auto scheme = slot.construct<Integrators::Scheme, ParticleDynamics::IntegratorAPI>();
    const auto commands = slot.require<Tasks::Queue>("commands");
    const auto atoms = slot.require<ClassicMD::Atoms>("atoms");
    scheme.executeOn(commands);
    // Lennard-Jones of the step needs a short one.
    scheme->dt = ForceFields::Pairs::StableStep;
    scheme.param("dt", &Integrators::Scheme::dt).range(1e-6f, 0.1f);
    composeStage<First, FirstCpu>(slot.branch(first), atoms, commands, scheme->dt);
    slot.emplace<Parallel::Body, Parallel::Part>("body", slot.mount<Parallel::Sequence>().ref());
    composeStage<Second, SecondCpu>(slot.branch(second), atoms, commands, scheme->dt);
    return scheme;
}

auto composeVerlet(NodeBuild& slot) {
    return composeIntegrator<Integrators::VerletPredict, Integrators::Cpu::VerletPredict, Integrators::VerletCorrect,
                             Integrators::Cpu::VerletCorrect>(slot, "predict", "correct");
}

auto composeKdk(NodeBuild& slot) {
    return composeIntegrator<Integrators::KdkKickDrift, Integrators::Cpu::KdkKickDrift, Integrators::KdkKick,
                             Integrators::Cpu::KdkKick>(slot, "drift", "kick");
}

// The threads of the CPU device every stage of the step splits its rows over: how many
// (0 — all of the device) and the fewest rows worth a thread of their own.
auto composeThreads(NodeBuild& root, Machine::CpuDevice& host, const Queue& commands) {
    auto threads = root.emplace<Tasks::Team>("threads", host.pool());
    threads.executeOn(commands);
    threads.param("workers", &Tasks::Team::workers).range(0u, uint32_t(host.pool().threads()));
    threads.param("grain", &Tasks::Team::grain).range(1u, 1u << 24);
    return threads;
}

// The region: the box and the vessel's shape; the laws of its walls below it.
auto composeSpace(NodeBuild region, const Queue& commands) {
    auto space = region.construct<Domain>();
    space.executeOn(commands);
    space.param("shape", &Domain::shape, checked(&Domain::setShapeText));
    space.param("origin", &Domain::origin, checked(&Domain::setOrigin));
    space.param("size", &Domain::size, checked(&Domain::setSize));
    auto laws = region.emplace<WallLaws>("laws", space);
    laws.executeOn(commands);
    laws.param("law", &WallLaws::law, checked(&WallLaws::setLaw))
        .choices({WallLaws::LawNames[0], WallLaws::LawNames[1], WallLaws::LawNames[2]});
    laws.param("restitution", &WallLaws::restitution, checked(&WallLaws::setRestitution)).range(0.0f, 1.0f);
    laws.param("stiffness", &WallLaws::stiffness, checked(&WallLaws::setStiffness)).range(1e-3f, 1e6f);
    laws.param("range", &WallLaws::range, checked(&WallLaws::setRange)).range(1e-3f, 10.0f);
    laws.param("exponent", &WallLaws::exponent, checked(&WallLaws::setExponent)).range(1.0f, 12.0f);
    return std::pair{std::move(space), std::move(laws)};
}

// The body of the step, a subprogram the scheme wraps: boundary conditions, then forces, in
// tree order.
auto composeInteractions(NodeBuild interactions, const ObjectBuild<ClassicMD::Atoms>& atoms,
                         const ObjectBuild<Domain>& space, const ObjectBuild<WallLaws>& laws, const Queue& commands) {
    auto boundary = interactions.branch("boundary");
    composeStage<Boundaries::Wrap, Boundaries::Cpu::Wrap>(boundary.branch("wrap"), atoms, commands, space->space());
    composeStage<Boundaries::WallConstraint, Boundaries::Cpu::WallConstraint>(boundary.branch("walls"), atoms, commands,
                                                                              laws);
    auto forces = interactions.branch("forces");
    composeStage<Boundaries::WallForce, Boundaries::Cpu::WallForce>(forces.branch("walls"), atoms, commands, laws);
    // Lennard-Jones between atoms: the well depth, the size of an atom, how far a pair feels.
    auto pairs =
        composeStage<ForceFields::Pairs, ForceFields::Cpu::Pairs>(forces.branch("lj"), atoms, commands, space->space());
    pairs.param("epsilon", pairs->potential.epsilon).range(0.0f, 1e3f);
    pairs.param("sigma", pairs->potential.sigma).range(1e-3f, 10.0f);
    pairs.param("cutoff", pairs->potential.cutoff).range(1e-3f, 30.0f);
    return interactions.construct<Parallel::Sequence>();
}

// The step is the program of its stages: the scheme (any IntegratorAPI a package implements,
// one fills the slot itself) around the interactions, then publication — a barrier, the point
// where readers (rendering) get particles and boundaries in the memory of the CPU device.
auto composeStep(NodeBuild step, Machine::CpuDevice& host, const ObjectBuild<ClassicMD::Atoms>& atoms,
                 const ObjectBuild<ClassicMD::AtomData>& data, const ObjectBuild<Domain>& space,
                 const ObjectBuild<Tasks::Team>& threads, const Queue& commands) {
    step.addSlot<ParticleDynamics::IntegratorAPI>("integrator");
    auto publish = step.branch("publish");
    auto& memory = host.memory().provider();
    publish
        .emplaceShared<ParticleDynamics::ParticleSource<ClassicMD::DataId>, ParticleDynamics::ParticleSourceAPI,
                       PipelineAPI>("particles", atoms, host.memory(), &data->table())
        .executeOn(commands);
    publish
        .emplaceShared<Boundaries::Cpu::BoundaryPublisher, Boundaries::BoundarySourceAPI, PipelineAPI>("boundaries",
                                                                                                       space, memory)
        .executeOn(commands);
    publish.construct<Pipeline, PipelineAPI>();
    auto program = step.construct<Parallel::Cpu::Executor, PipelineAPI>(atoms->parts(), host.memory(), threads);
    program.executeOn(commands);
    return program;
}

// The branch object is the loop that steps it, run as the branch service; `run <steps>` is
// a job the console watches (`--watch`): the loop holds it until the next run.
void composeLoop(NodeBuild& root, const ObjectBuild<Parallel::Cpu::Executor>& step, const Queue& commands) {
    auto loop = root.construct<Tasks::Loop>(step, commands);
    loop.executeOn(commands);
    loop.action<uint64_t>("run",
                          [](Tasks::Loop& self, Lattice::ActionContext& context, uint64_t steps) {
                              context.present(self.runSteps(steps));
                          },
                          {"steps"});
    loop.service(&Tasks::Loop::run, &Tasks::Loop::requestStop);
}
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<ParticleDynamics::IntegratorAPI, composeVerlet>("Verlet"),
    Lattice::implementation<ParticleDynamics::IntegratorAPI, composeKdk>("KDK"),
};

extern "C" constinit const Lattice::Package lattice_package{
    .id = "ClassicMD",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Nodes", .min = {1, 0, 0}}},
    .implementations = implementations,
};

// Commands of the simulation thread: every export runs through them, so reads, writes and
// calls never overlap a step.
extern "C" void compose(NodeBuild root) {
    auto commands = root.emplace<Tasks::Queue>("commands");
    auto host = root.mount<Machine::CpuDevice>().ref();
    auto threads = composeThreads(root, *host, commands);
    auto data = root.emplace<ClassicMD::AtomData, Data::Rows, Lattice::Table>("data", host->memory());
    data.executeOn(commands);
    Lattice::exportTable(data);
    auto atoms =
        root.emplace<ClassicMD::Atoms>("atoms", Data::Table::Shape{.parts = Parts, .capacity = AtomCount / Parts});
    atoms.executeOn(commands);
    auto [space, laws] = composeSpace(root.branch("space"), commands);
    // Временно, до генераторов: атомы не ближе размера атома (σ 0.2) друг к другу.
    ClassicMD::fillRegion(*atoms, host->memory(), *space, AtomCount, 0.05f, 1.0f, 0.2f);
    // The body the scheme of the step wraps: this branch's interactions.
    auto body = composeInteractions(root.branch("interactions"), atoms, space, laws, commands);
    root.focus<Parallel::Sequence>().set(body.ref());
    auto step = composeStep(root.branch("step"), *host, atoms, data, space, threads, commands);
    composeLoop(root, step, commands);
}

namespace {
// The stages of a subtree in tree order; a body takes the stages of its subprogram in its place.
void appendStages(const NodeConfigure& from, const NodeConfigure& root, std::vector<Parallel::Cpu::Stage>& stages,
                  int depth = 0) {
    if (depth > 16) throw std::runtime_error("a body of the step calls itself");
    for (const auto& [part, node] : from.collectNodes<Parallel::Part>()) {
        if (const auto* body = dynamic_cast<const Parallel::Body*>(part)) {
            for (const auto& subprogram : root.collectNodes<Parallel::Sequence>())
                if (subprogram.object == &body->body) appendStages(subprogram.node, root, stages, depth + 1);
        } else if (auto* model = dynamic_cast<Parallel::StageModelAPI*>(part)) {
            const auto kernels = node.children<Parallel::Cpu::KernelAPI>();
            stages.push_back({model, kernels.empty() ? nullptr : kernels.front()});
        }
    }
}

// The program of the step: the stages of its subtree in tree order — the scheme with the body in
// it — then the opaque stages of the step's node, publication.
void configureProgram(const NodeConfigure& root) {
    for (auto [program, node] : root.collectNodes<Parallel::Cpu::Executor>()) {
        std::vector<Parallel::Cpu::Stage> stages;
        appendStages(node, root, stages);
        for (auto* opaque : node.children<PipelineAPI>()) stages.push_back({.opaque = opaque});
        program->setStages(std::move(stages));
    }
}
}

// Every pipeline takes the stages now below it, the program its stages: a new integrator on the
// slot reaches the step here, before the old one goes.
extern "C" void configure(NodeConfigure root) {
    Lattice::configurePipelines(root);
    configureProgram(root);
}
