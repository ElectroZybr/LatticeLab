#include <Lattice/Composition.hpp>
#include <boundariescpu/BoundaryPublisher.hpp>
#include <boundariescpu/Domain.hpp>
#include <boundariescpu/HardWalls.hpp>
#include <boundariescpu/PeriodicWrap.hpp>
#include <boundariescpu/SoftWalls.hpp>
#include <boundariescpu/WallLaws.hpp>
#include <classicmd/AtomData.hpp>
#include <classicmd/AtomStorage.hpp>
#include <classicmd/FillRegion.hpp>
#include <expected>
#include <forcefieldscpu/PairForces.hpp>
#include <integrators/KDK.hpp>
#include <integrators/Verlet.hpp>
#include <machine/CpuDevice.hpp>
#include <particledynamics/BoundaryCondition.hpp>
#include <particledynamics/ForceField.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticlePublisher.hpp>
#include <tasks/Loop.hpp>
#include <tasks/Queue.hpp>
#include <tasks/Team.hpp>
#include <type_traits>

namespace {

using Boundaries::Cpu::Domain;
using Boundaries::Cpu::WallLaws;
using Lattice::ObjectBuild;
using Lattice::Pipeline;
using Lattice::PipelineAPI;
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

// An integrator on the slot of the step, itself a stage of it: its atoms, the interactions it
// runs between its halves and the commands of the simulation thread are found around the slot.
template<class Integrator>
auto composeIntegrator(NodeBuild& slot) {
    auto integrator = slot.construct<Integrator, ParticleDynamics::IntegratorAPI, PipelineAPI>(
        slot.require<ClassicMD::AtomStorage>("atoms"), slot.require<PipelineAPI>("interactions"),
        slot.require<Tasks::Team>("threads"));
    integrator.executeOn(slot.require<Tasks::Queue>("commands"));
    // Lennard-Jones of the step needs a short one.
    integrator->dt = ForceFields::Cpu::PairForces::StableStep;
    integrator.param("dt", &Integrator::dt).range(1e-6f, 0.1f);
    return integrator;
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

// What the integrator runs between its halves, in tree order: boundary conditions, then forces.
void composeInteractions(NodeBuild interactions, const ObjectBuild<ClassicMD::AtomStorage>& atoms,
                         const ObjectBuild<Domain>& space, const ObjectBuild<WallLaws>& laws,
                         const ObjectBuild<Tasks::Team>& threads, const Queue& commands) {
    auto boundary = interactions.branch("boundary");
    boundary.emplace<Boundaries::Cpu::PeriodicWrap, ParticleDynamics::BoundaryCondition, PipelineAPI>(
        "wrap", atoms, space->space(), threads);
    boundary.emplace<Boundaries::Cpu::HardWalls, ParticleDynamics::BoundaryCondition, PipelineAPI>("walls", atoms, laws,
                                                                                                   threads);
    boundary.construct<Pipeline, PipelineAPI>();
    auto forces = interactions.branch("forces");
    forces.emplace<Boundaries::Cpu::SoftWalls, ParticleDynamics::ForceField, PipelineAPI>("walls", atoms, laws,
                                                                                          threads);
    // Lennard-Jones between atoms: the well depth, the size of an atom, how far a pair feels.
    auto pairs = forces.emplace<ForceFields::Cpu::PairForces, ParticleDynamics::ForceField, PipelineAPI>(
        "lj", atoms, space->space(), threads);
    pairs.executeOn(commands);
    pairs.param("epsilon", pairs->potential.epsilon).range(0.0f, 1e3f);
    pairs.param("sigma", pairs->potential.sigma).range(1e-3f, 10.0f);
    pairs.param("cutoff", pairs->potential.cutoff).range(1e-3f, 30.0f);
    forces.construct<Pipeline, PipelineAPI>();
    interactions.construct<Pipeline, PipelineAPI>();
}

// The step: the scheme (any IntegratorAPI a package implements, one fills the slot itself),
// then publication — the point where readers (rendering) get particles and boundaries in
// the memory of the CPU device.
auto composeStep(NodeBuild step, Machine::CpuDevice& host, const ObjectBuild<ClassicMD::AtomStorage>& atoms,
                 const ObjectBuild<ClassicMD::AtomData>& data, const ObjectBuild<Domain>& space,
                 const ObjectBuild<Tasks::Team>& threads, const Queue& commands) {
    step.addSlot<ParticleDynamics::IntegratorAPI>("integrator");
    auto publish = step.branch("publish");
    auto& memory = host.memory().provider();
    publish
        .emplaceShared<ParticleDynamics::ParticlePublisher<ClassicMD::DataId>, ParticleDynamics::ParticleSourceAPI,
                       PipelineAPI>("particles", atoms, memory, data.get(), threads.get())
        .executeOn(commands);
    publish
        .emplaceShared<Boundaries::Cpu::BoundaryPublisher, Boundaries::BoundarySourceAPI, PipelineAPI>("boundaries",
                                                                                                       space, memory)
        .executeOn(commands);
    publish.construct<Pipeline, PipelineAPI>();
    return step.construct<Pipeline, PipelineAPI>();
}

// The branch object is the loop that steps it, run as the branch service; `run <steps>` is
// a job the console watches (`--watch`): the loop holds it until the next run.
void composeLoop(NodeBuild& root, const ObjectBuild<Pipeline>& step, const Queue& commands) {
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
    Lattice::implementation<ParticleDynamics::IntegratorAPI, composeIntegrator<Integrators::Verlet>>("Verlet"),
    Lattice::implementation<ParticleDynamics::IntegratorAPI, composeIntegrator<Integrators::KDK>>("KDK"),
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
    auto data = root.emplace<ClassicMD::AtomData, Data::NamedSoA, Lattice::Table>("data");
    data.executeOn(commands);
    Lattice::exportTable(data);
    auto atoms = root.emplace<ClassicMD::AtomStorage, ParticleDynamics::ParticleStorage, Lattice::Table>("atoms");
    atoms.executeOn(commands);
    Lattice::exportTable(atoms);
    auto [space, laws] = composeSpace(root.branch("space"), commands);
    // Временно, до генераторов: 1000 атомов не ближе размера атома (σ 0.2) друг к другу.
    ClassicMD::fillRegion(*atoms, *space, 1000, 0.05f, 1.0f, 0.2f);
    composeInteractions(root.branch("interactions"), atoms, space, laws, threads, commands);
    auto step = composeStep(root.branch("step"), *host, atoms, data, space, threads, commands);
    composeLoop(root, step, commands);
}

// Every pipeline takes the stages now below it: a new integrator on the slot reaches the step
// here, before the old one goes.
extern "C" void configure(NodeConfigure root) { Lattice::configurePipelines(root); }
