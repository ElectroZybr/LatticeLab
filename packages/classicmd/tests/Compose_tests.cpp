#include <lattice-test/Tests.hpp>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <classicmd/AtomStorage.hpp>
#include <Lattice/kernel/PipelineAPI.hpp>
#include <filesystem>
#include <nodes/Network.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticlePublisher.hpp>
#include <tasks/Loop.hpp>

using namespace Lattice;

// The branch as the runtime builds it: its object is the loop over `step`, whose stages are the
// chosen integrator and the publishers; steps of the loop move the atoms and publish them.
TEST(ClassicMD_branchStepsThroughItsLoop, Lattice::Fixture) {
    const auto project = std::filesystem::current_path();
    DLLoader libraries;
    Context runtime;
    PackageManager packages{runtime.blueprints, libraries};
    for (const auto* name : {"stdio", "nodes", "classicmd"}) packages.scanDirectory(project / "packages" / name);
    packages.checkCandidates();
    REQUIRE((packages.loadCandidates() == 3), "StdIo, Nodes and ClassicMD load");
    auto& nodes = runtime.nodes;
    const auto root = nodes.factory.folder(InvalidNodeId, "root");
    NodeBuild{root, nodes}.emplaceShared<Nodes::Network>(
        "network", "test", std::vector<Control::PackageVersion>{}, [](std::string_view) { return std::string{}; },
        [] { return Control::Keys::generate(); });
    try {
        nodes.builder.add(root, runtime.blueprints.resolve("Nodes::Self"), "self");
    } catch (const std::exception& error) {
        nodes.ops.destroyBranch(root);
        SKIP(error.what()); // the devices of this machine: without a GPU there is no node
    }
    const auto branch = nodes.builder.add(root, runtime.blueprints.resolve("ClassicMD"), "Universe1");
    // The configuration chooses the integrator (config/ClassicMD.toml); here the test does.
    const auto step = nodes.registry.find("step", branch);
    const auto slot = nodes.registry.find("integrator", step, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>());
    REQUIRE((nodes.choices.select(slot, "Verlet")), "Verlet is an implementation of the slot");
    nodes.ops.maintain();
    auto* loop = static_cast<Tasks::Loop*>(nodes.factory.resolve(branch, runtime.blueprints.id<Tasks::Loop>()));
    using Publisher = ParticleDynamics::ParticlePublisher<ClassicMD::DataId>;
    const auto publish = nodes.registry.find("publish", step);
    const auto particles = nodes.registry.find("particles", publish, runtime.blueprints.id<Publisher>());
    auto* publisher =
        particles == InvalidNodeId
            ? nullptr
            : static_cast<Publisher*>(nodes.factory.resolve(particles, runtime.blueprints.id<Publisher>()));
    REQUIRE((loop && publisher), "the loop is the branch object, the publisher a stage of its step");
    REQUIRE((nodes.factory.resolve(slot, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>()) != nullptr),
            "the slot holds the integrator");
    auto* stages = static_cast<Pipeline*>(nodes.factory.resolve(step, runtime.blueprints.id<Pipeline>()));
    REQUIRE((stages && stages->size() == 2), "configure gave the step the integrator and publication");
    const auto before = publisher->particles().latest()->stamp();
    const auto job = loop->runSteps(3);
    REQUIRE((loop->steps() == 3 && job.progress().done == 3 &&
             job.completion().status() == Async::Completion::Status::Ready),
            "without the service the steps run at once");
    REQUIRE((publisher->particles().latest()->stamp() != before), "a step publishes the particles");
    nodes.ops.destroyBranch(root);
}
