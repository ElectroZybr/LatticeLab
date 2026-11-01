#include <lattice-test/Tests.hpp>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <classicmd/ClassicMD.hpp>
#include <filesystem>
#include <nodes/Network.hpp>
#include <tasks/Loop.hpp>

using namespace Lattice;

// The branch as the runtime builds it: its object is the loop, the simulation a child that
// configure gives the chosen integrator; steps of the loop move the atoms and publish them.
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
    const auto slot =
        nodes.registry.find("integrator", branch, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>());
    REQUIRE((nodes.choices.select(slot, "Verlet")), "Verlet is an implementation of the slot");
    nodes.ops.maintain();
    auto* loop = static_cast<Tasks::Loop*>(nodes.factory.resolve(branch, runtime.blueprints.id<Tasks::Loop>()));
    const auto child = nodes.registry.find("simulation", branch, runtime.blueprints.id<ClassicMD::ClassicMD>());
    auto* simulation = child == InvalidNodeId ? nullptr
                                              : static_cast<ClassicMD::ClassicMD*>(nodes.factory.resolve(
                                                    child, runtime.blueprints.id<ClassicMD::ClassicMD>()));
    REQUIRE((loop && simulation), "the loop is the branch object, the simulation its child");
    REQUIRE((simulation->integrator() != nullptr), "configure gave the simulation the integrator");
    const auto before = simulation->particles().latest()->stamp();
    const auto job = loop->runSteps(3);
    REQUIRE((loop->steps() == 3 && job.progress().done == 3 &&
             job.completion().status() == Async::Completion::Status::Ready),
            "without the service the steps run at once");
    REQUIRE((simulation->particles().latest()->stamp() != before), "a step publishes the particles");
    nodes.ops.destroyBranch(root);
}
