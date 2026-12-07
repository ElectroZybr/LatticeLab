#include <lattice-test/Tests.hpp>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <classicmd/Atoms.hpp>
#include <Lattice/kernel/PipelineAPI.hpp>
#include <filesystem>
#include <nodes/Network.hpp>
#include <parallelcpu/Executor.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSource.hpp>
#include <tasks/Loop.hpp>

using namespace Lattice;

// The branch as the runtime builds it: its object is the loop over `step`, whose stages are the
// chosen integrator and the publishers; steps of the loop move the atoms and publish them.
TEST(ClassicMD_branchStepsThroughItsLoop, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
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
    using Publisher = ParticleDynamics::ParticleSource<ClassicMD::DataId>;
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
    // Published versions reach their replica when the CPU device is served (maintain).
    const auto published = [&](size_t part = 0) {
        auto& publication = publisher->particles();
        const auto latest = publication.source(publication.fields().front(), part).latest();
        return latest ? std::optional(latest->stamp()) : std::nullopt;
    };
    nodes.ops.maintain();
    const auto before = published();
    const auto job = loop->runSteps(3);
    REQUIRE((loop->steps() == 3 && job.progress().done == 3 &&
             job.completion().status() == Async::Completion::Status::Ready),
            "without the service the steps run at once");
    nodes.ops.maintain();
    REQUIRE((before && published() && published() != before), "a step publishes the particles");
    const auto programNode = nodes.registry.find("program", step, runtime.blueprints.id<Parallel::Cpu::Executor>());
    auto* program = static_cast<Parallel::Cpu::Executor*>(
        nodes.factory.resolve(programNode, runtime.blueprints.id<Parallel::Cpu::Executor>()));
    REQUIRE((program && program->program().instructions.size() == 6 * 4),
            "the program: two halves of Verlet, wrap, two walls, pairs — over four parts");
    const auto writes = [&](size_t instruction) {
        std::vector<std::string_view> names;
        for (const auto& name : program->program().instructions[instruction].outputs) names.push_back(name.text);
        return names;
    };
    REQUIRE((writes(0) == std::vector<std::string_view>{"Pos", "Force"} &&
             writes(4 * 4) == std::vector<std::string_view>{"Force"} &&
             writes(5 * 4) == std::vector<std::string_view>{"Vel"}),
            "the first half first, pairs before the second half, the second half last");

    const auto atomsNode = nodes.registry.find("atoms", branch, runtime.blueprints.id<ClassicMD::Atoms>());
    REQUIRE(atomsNode != InvalidNodeId);
    const auto callAtoms = [&](std::string_view name, std::vector<Value> args) {
        ActionContext ctx{atomsNode};
        nodes.exports.invoke(nodes.exports.find(atomsNode, name), ctx, args);
        return std::get<Value>(ctx.output().front());
    };
    const auto cols = callAtoms("columns", {}).get<Array>();
    REQUIRE((cols.size() == 11 && cols.front().get<Object>().at("name").get<std::string>() == "x" &&
             cols.back().get<Object>().at("name").get<std::string>() == "DataId"));
    const auto window = callAtoms("rows", {Value{int64_t{248}}, Value{int64_t{5}}}).get<Object>();
    REQUIRE((window.at("total").get<int64_t>() == 1000 && window.at("rows").get<Array>().size() == 5));
    const auto beforeEdit = published(1);
    {
        ActionContext ctx{atomsNode};
        const std::vector<Value> args{Value{int64_t{251}}, Value{"x"}, Value{1.25}};
        nodes.exports.invoke(nodes.exports.find(atomsNode, "set"), ctx, args);
    }
    nodes.ops.maintain();
    REQUIRE((published(1) && published(1) != beforeEdit), "editing an atom publishes immediately without stepping");
    const auto edited = callAtoms("rows", {Value{int64_t{251}}, Value{int64_t{1}}}).get<Object>();
    REQUIRE(edited.at("rows").get<Array>()[0].get<Array>()[0].get<double>() == 1.25);

    // steps & sim_time counters + cross-type link propagation via maintain()
    const ExportId stepsId = nodes.exports.find(branch, "steps");
    const ExportId simTimeId = nodes.exports.find(branch, "sim_time");
    REQUIRE((stepsId != InvalidExportId && simTimeId != InvalidExportId), "ClassicMD exports steps and sim_time");
    CHECK(nodes.exports.value<int64_t>(stepsId) == 3);
    const double initialSimTime = nodes.exports.value<double>(simTimeId);
    CHECK(initialSimTime > 0.0);

    double linkedStep = -1.0;
    const ExportId linkedStepId = NodeBuild{root, nodes}.param("linkedStep", linkedStep);
    REQUIRE(nodes.exports.link(linkedStepId, stepsId));
    CHECK(linkedStep == 3.0);

    (void)loop->runSteps(4);
    CHECK(nodes.exports.value<int64_t>(stepsId) == 7);
    nodes.ops.maintain();
    CHECK(linkedStep == 7.0);
    CHECK(nodes.exports.value<double>(simTimeId) > initialSimTime);

    nodes.ops.destroyBranch(root);
}
