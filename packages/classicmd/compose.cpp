#include <Lattice/Composition.hpp>
#include <boundaries/ShapeText.hpp>
#include <classicmd/AtomData.hpp>
#include <classicmd/AtomStorage.hpp>
#include <classicmd/BoundaryConditions.hpp>
#include <classicmd/Domain.hpp>
#include <forcefieldscpu/PairForces.hpp>
#include <boundariescpu/PeriodicWrap.hpp>
#include <classicmd/WallForces.hpp>
#include <classicmd/WallLaws.hpp>
#include <classicmd/ClassicMD.hpp>
#include <integrators/KDK.hpp>
#include <integrators/Verlet.hpp>
#include <particledynamics/BoundaryCondition.hpp>
#include <particledynamics/ForceField.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <tasks/Queue.hpp>
#include <tasks/Team.hpp>
#include <machine/CpuDevice.hpp>

namespace {

using Lattice::Pipeline;
using Lattice::PipelineAPI;

constexpr std::string_view Vessel = "cube(10)";

Boundaries::Shape shapeOf(std::string_view text) {
    auto shape = Boundaries::parseShape(text);
    if (!shape) throw Lattice::Exception<ClassicMD::Domain>("shape '{}': {}", text, shape.error().message);
    return std::move(*shape);
}

// An integrator on the slot of a simulation: its atoms, the step it runs between its halves
// and the commands of the simulation thread are the slot's neighbours.
template<class Integrator>
auto composeIntegrator(NodeBuild& slot) {
    auto integrator = slot.construct<Integrator, ParticleDynamics::IntegratorAPI>(
        slot.require<ClassicMD::AtomStorage>("atoms"), slot.require<Lattice::PipelineAPI>("step"),
        slot.require<Tasks::Team>("threads"));
    integrator.executeOn(slot.require<Tasks::Queue>("commands"));
    // Lennard-Jones of the step needs a short one.
    integrator->dt = ForceFields::Cpu::PairForces::StableStep;
    integrator.param("dt", &Integrator::dt).range(1e-6f, 0.1f);
    return integrator;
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

extern "C" void compose(NodeBuild root) {
    // Commands of the simulation thread: every export below runs through them, so
    // reads, writes and calls never overlap a step.
    auto commands = root.emplace<Tasks::Queue>("commands");

    // The threads of the CPU device every stage of the step splits its rows over: how many
    // (0 — all of the device) and the fewest rows worth a thread of their own.
    auto host = root.mount<Machine::CpuDevice>().ref();
    auto threads = root.emplace<Tasks::Team>("threads", host->pool());
    threads.executeOn(commands);
    threads.param("workers", &Tasks::Team::workers).range(0u, uint32_t(host->pool().threads()));
    threads.param("grain", &Tasks::Team::grain).range(1u, 1u << 24);

    auto data = root.emplace<ClassicMD::AtomData, Data::NamedSoA, Lattice::Table>("data");
    data.executeOn(commands);
    Lattice::exportTable(data);
    auto atoms = root.emplace<ClassicMD::AtomStorage, ParticleDynamics::ParticleStorage, Lattice::Table>("atoms");
    atoms.executeOn(commands);
    Lattice::exportTable(atoms);

    // The region: the box and the vessel's shape; the laws of its walls below it.
    auto region = root.branch("space");
    auto space = region.construct<ClassicMD::Domain>(Boundaries::Space(glm::vec3(-2.0f), glm::vec3(4.0f)),
                                                     shapeOf(Vessel), std::string(Vessel));
    space.executeOn(commands);
    // The shape as text: parsed on the simulation thread, refused with the part at fault.
    space.param("shape", &ClassicMD::Domain::shape,
                [](ClassicMD::Domain& domain, const std::string& text) -> Lattice::ParamResult {
                    auto shape = Boundaries::parseShape(text);
                    if (!shape) {
                        auto& error = shape.error();
                        return Lattice::reject(Lattice::ParamError::Invalid, error.message, error.begin, error.end,
                                               std::move(error.expected));
                    }
                    domain.setShape(*shape, text);
                    return {};
                });
    space.param("origin", &ClassicMD::Domain::origin,
                [](ClassicMD::Domain& domain, const glm::vec3& origin) -> Lattice::ParamResult {
                    domain.setBox(origin, domain.size);
                    return {};
                });
    space.param("size", &ClassicMD::Domain::size,
                [](ClassicMD::Domain& domain, const glm::vec3& size) -> Lattice::ParamResult {
                    if (!(size.x > 0.0f && size.y > 0.0f && size.z > 0.0f))
                        return Lattice::reject(Lattice::ParamError::Range, "every side of the box must be positive");
                    domain.setBox(domain.origin, size);
                    return {};
                });
    auto laws = region.emplace<ClassicMD::WallLaws>("laws", space);
    laws.executeOn(commands);
    // Every law param builds the walls anew; a hard wall reads restitution, a soft one the rest.
    const auto lawParam = [&laws](std::string_view name, auto member) {
        using Value = std::remove_cvref_t<decltype(std::declval<ClassicMD::WallLaws&>().*member)>;
        return laws.param(name, member,
                          [member](ClassicMD::WallLaws& walls, const Value& value) -> Lattice::ParamResult {
                              walls.*member = value;
                              walls.changed();
                              return {};
                          });
    };
    lawParam("law", &ClassicMD::WallLaws::law)
        .choices(
            {ClassicMD::WallLaws::LawNames[0], ClassicMD::WallLaws::LawNames[1], ClassicMD::WallLaws::LawNames[2]});
    lawParam("restitution", &ClassicMD::WallLaws::restitution).range(0.0f, 1.0f);
    lawParam("stiffness", &ClassicMD::WallLaws::stiffness).range(1e-3f, 1e6f);
    lawParam("range", &ClassicMD::WallLaws::range).range(1e-3f, 10.0f);
    lawParam("exponent", &ClassicMD::WallLaws::exponent).range(1.0f, 12.0f);
    // Atoms no closer than the size of one: pair forces would throw them apart.
    ClassicMD::fillRegion(*atoms, *space, 1000, 0.05f, 1.0f, 0.2f);

    // The step: everything between the integrator's halves, in tree order.
    auto step = root.branch("step");
    auto boundaries = step.branch("boundary");
    boundaries.emplace<Boundaries::Cpu::PeriodicWrap, ParticleDynamics::BoundaryCondition, PipelineAPI>(
        "wrap", atoms, space->space(), threads);
    boundaries.emplace<ClassicMD::HardWalls, ParticleDynamics::BoundaryCondition, PipelineAPI>("walls", atoms, laws,
                                                                                               threads);
    boundaries.construct<Pipeline, PipelineAPI>();
    auto forces = step.branch("forces");
    forces.emplace<ClassicMD::SoftWalls, ParticleDynamics::ForceField, PipelineAPI>("walls", atoms, laws, threads);
    // Lennard-Jones between atoms: the well depth, the size of an atom, how far a pair feels.
    auto pairs = forces.emplace<ForceFields::Cpu::PairForces, ParticleDynamics::ForceField, PipelineAPI>(
        "lj", atoms, space->space(), threads);
    pairs.executeOn(commands);
    pairs.param("epsilon", pairs->potential.epsilon).range(0.0f, 1e3f);
    pairs.param("sigma", pairs->potential.sigma).range(1e-3f, 10.0f);
    pairs.param("cutoff", pairs->potential.cutoff).range(1e-3f, 30.0f);
    forces.construct<Pipeline, PipelineAPI>();
    step.construct<Pipeline, PipelineAPI>();

    // The scheme of the step: any IntegratorAPI a package implements (one fills it itself).
    root.addSlot<ParticleDynamics::IntegratorAPI>("integrator");

    // The branch object is the simulation itself, run as the branch service and shared
    // with readers (rendering) as published particles and boundaries in the memory of its CPU device.
    auto simulation =
        root.constructShared<ClassicMD::ClassicMD, ParticleDynamics::ParticleSourceAPI, Boundaries::BoundarySourceAPI>(
            atoms, commands, host->memory().provider(), space.get(), data.get(), threads.get());
    simulation.executeOn(commands);
    simulation.param("cell_size", &ClassicMD::ClassicMD::cellSize);
    simulation.action("step", &ClassicMD::ClassicMD::step);
    simulation.action("run", &ClassicMD::ClassicMD::runSteps, {"steps"});
    simulation.action("progress", [](ClassicMD::ClassicMD& self, Lattice::ActionContext& context) {
        const auto progress = self.progress();
        context.emit(Lattice::Value{Lattice::Object{{"phase", std::string(progress.phase)},
                                                    {"done", int64_t(progress.done)},
                                                    {"total", int64_t(progress.total)},
                                                    {"unit", std::string(progress.unit)}}});
    });
    simulation.service(&ClassicMD::ClassicMD::run, &ClassicMD::ClassicMD::requestStop);
}

// The simulation takes the integrator now on the slot: replacing it reaches the simulation
// here, before the old one goes, and the simulation never depends on it.
extern "C" void configure(NodeConfigure root) {
    Lattice::configurePipelines(root);
    auto* simulation = root.self<ClassicMD::ClassicMD>();
    auto* integrator = root.find<ParticleDynamics::IntegratorAPI>("integrator");
    if (simulation->integrator() != integrator) simulation->setIntegrator(integrator);
}
