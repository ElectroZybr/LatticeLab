#include <lattice-test/Tests.hpp>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <classicmd/Atoms.hpp>
#include <Lattice/kernel/PipelineAPI.hpp>
#include <filesystem>
#include <machinewgpu/GpuDevice.hpp>
#include <nodes/Network.hpp>
#include <parallel/Planner.hpp>
#include <parallel/ProgramTables.hpp>
#include <parallelwgpu/Program.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSource.hpp>

using namespace Lattice;

// The branch as the runtime builds it: its object is the loop over `step`, whose stages are the
// chosen integrator and the publishers; steps of the loop move the atoms and publish them.
TEST(ClassicMD_branchStepsThroughItsLoop, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT; // the application root with the built packages
    DLLoader libraries;
    Context runtime;
    PackageManager packages{runtime.blueprints, libraries};
    for (const auto* name : {"stdio", "nodes", "scheduler", "classicmd"})
        packages.scanDirectory(project / "packages" / name);
    packages.checkCandidates();
    REQUIRE((packages.loadCandidates() == 4), "StdIo, Nodes, Scheduler and ClassicMD load");
    auto& nodes = runtime.nodes;
    const auto root = nodes.factory.folder(InvalidNodeId, "root");
    NodeBuild{root, nodes}
        .emplace<Nodes::Network>(
            "network", "test", std::vector<Control::PackageVersion>{}, [](std::string_view) { return std::string{}; },
            [] { return Control::Keys::generate(); })
        .share();
    try {
        nodes.builder.add(root, runtime.blueprints.resolve("Nodes::Self"), "self");
    } catch (const std::exception& error) {
        nodes.ops.destroyBranch(root);
        SKIP(error.what()); // the devices of this machine: without a GPU there is no node
    }
    const auto branch = nodes.builder.add(root, runtime.blueprints.resolve("ClassicMD"), "Universe1");
    const auto schedulerBranch = nodes.builder.add(root, runtime.blueprints.resolve("Scheduler"), "Scheduler");
    const ExportId policyParam = nodes.exports.find(schedulerBranch, "policy");
    REQUIRE((policyParam != InvalidExportId), "Scheduler exposes policy choice");
    REQUIRE((nodes.exports.set(policyParam, Value{"Manual"})), "Manual is an implementation of Scheduler/policy");
    // The configuration chooses the integrator (config/ClassicMD.toml); here the test does.
    const auto step = nodes.registry.find("step", branch);
    const auto interactions = nodes.registry.find("interactions", step);
    REQUIRE((nodes.registry.find("interactions", branch) == InvalidNodeId && interactions != InvalidNodeId),
            "interactions subprogram lives inside step, not directly on branch root");
    const auto slot = nodes.registry.find("integrator", step, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>());
    REQUIRE((nodes.choices.select(slot, "Verlet")), "Verlet is an implementation of the slot");
    nodes.ops.maintain();
    const auto runId = nodes.exports.find(branch, "run");
    const ExportId stepsId = nodes.exports.find(branch, "steps");
    const ExportId simTimeId = nodes.exports.find(branch, "sim_time");
    REQUIRE((runId != InvalidExportId && stepsId != InvalidExportId && simTimeId != InvalidExportId),
            "ClassicMD exports run, steps and sim_time on the root node");
    REQUIRE((nodes.registry.find("clock", branch) == InvalidNodeId),
            "counters belong to ClassicMD root node (no separate StepClock node)");
    const auto runSteps = [&](uint64_t count) -> Async::Job {
        ActionContext ctx{branch};
        const std::vector<Value> args{Value{static_cast<int64_t>(count)}};
        nodes.exports.invoke(runId, ctx, args);
        return std::get<ActionView>(ctx.output().front()).as<Async::Job>();
    };
    using Publisher = ParticleDynamics::ParticleSource<ClassicMD::DataId>;
    const auto publish = nodes.registry.find("publish", step);
    const auto particles = nodes.registry.find("particles", publish, runtime.blueprints.id<Publisher>());
    auto* publisher =
        particles == InvalidNodeId
            ? nullptr
            : static_cast<Publisher*>(nodes.factory.resolve(particles, runtime.blueprints.id<Publisher>()));
    REQUIRE((publisher != nullptr), "the publisher is a stage of its step");
    REQUIRE((nodes.factory.resolve(slot, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>()) != nullptr),
            "the slot holds the integrator");
    auto* program = static_cast<Parallel::Hybrid::Program*>(
        nodes.factory.resolve(step, runtime.blueprints.id<Parallel::Hybrid::Program>()));
    REQUIRE((program != nullptr), "the step is the hybrid program");
    const auto placementNode =
        nodes.registry.find("placement", step, runtime.blueprints.id<Parallel::PlacementTable>());
    const auto programTableNode = nodes.registry.find("program", step, runtime.blueprints.id<Parallel::ProgramTable>());
    REQUIRE((placementNode != InvalidNodeId && programTableNode != InvalidNodeId),
            "step exposes transparent placement and program tables");
    auto* placement = static_cast<Parallel::PlacementTable*>(
        nodes.factory.resolve(placementNode, runtime.blueprints.id<Parallel::PlacementTable>()));
    auto* progTable = static_cast<Parallel::ProgramTable*>(
        nodes.factory.resolve(programTableNode, runtime.blueprints.id<Parallel::ProgramTable>()));
    REQUIRE((placement->size() == 1 && placement->rules()[0].device == "cpu0"));
    // Published versions reach their replica when the CPU device is served (maintain).
    const auto published = [&](size_t part = 0) {
        auto& publication = publisher->particles();
        const auto latest = publication.source(publication.fields().front(), part).latest();
        return latest ? std::optional(latest->stamp()) : std::nullopt;
    };
    nodes.ops.maintain();
    const auto before = published();
    const auto job = runSteps(3);
    REQUIRE((nodes.exports.value<int64_t>(stepsId) == 3 && job.progress().done == 3 &&
             job.completion().status() == Async::Completion::Status::Ready),
            "without the service the steps run at once");
    nodes.ops.maintain();
    REQUIRE((before && published() && published() != before), "a step publishes the particles");
    REQUIRE((program->program().instructions.size() == 6 + 1 &&
             program->program().instructions.back().kind == Parallel::InstructionKind::Publish),
            "the program: two halves of Verlet, wrap, two walls, pairs — on 1 active BSP part, then publication");
    const auto writes = [&](size_t instruction) {
        std::vector<std::string_view> names;
        for (const auto& name : program->program().instructions[instruction].outputs) names.push_back(name.text);
        return names;
    };
    REQUIRE((writes(0) == std::vector<std::string_view>{"Pos", "Force"} &&
             writes(4) == std::vector<std::string_view>{"Force"} && writes(5) == std::vector<std::string_view>{"Vel"}),
            "the first half first, pairs before the second half, the second half last");

    const auto atomsNode = nodes.registry.find("atoms", branch, runtime.blueprints.id<ClassicMD::Atoms>());
    REQUIRE(atomsNode != InvalidNodeId);
    ExportsView exports{nodes};
    REQUIRE((exports.find(branch, "AtomData") != InvalidExportId), "ClassicMD exports AtomData table on root");
    const ExportId part0 = exports.find(atomsNode, "part0");
    REQUIRE((part0 != InvalidExportId && exports.kind(part0) == ExportKind::Table), "atoms exports part0 table");
    const auto cols = exports.tableColumns(part0);
    REQUIRE((cols.size() == 11 && cols.front().name == "x" && cols.back().name == "DataId"));
    const auto window = exports.readTableRows(part0, {.firstRow = 248, .rowCount = 5});
    REQUIRE((window.totalRows == 1000 && window.rows.size() == 5));
    const auto beforeEdit = published(0);
    exports.setTableCell(part0, 251, "x", Value{1.25});
    nodes.ops.maintain();
    REQUIRE((published(0) && published(0) != beforeEdit), "editing an atom publishes immediately without stepping");
    const auto edited = exports.readTableRows(part0, {.firstRow = 251, .rowCount = 1});
    REQUIRE(edited.rows[0].get<Array>()[0].get<double>() == 1.25);

    // steps & sim_time counters + cross-type link propagation via maintain()
    CHECK(nodes.exports.value<int64_t>(stepsId) == 3);
    const double initialSimTime = nodes.exports.value<double>(simTimeId);
    CHECK(initialSimTime > 0.0);

    double linkedStep = -1.0;
    const ExportId linkedStepId = NodeBuild{root, nodes}.param("linkedStep", linkedStep);
    REQUIRE(nodes.exports.link(linkedStepId, stepsId));
    CHECK(linkedStep == 3.0);

    (void)runSteps(4);
    CHECK(nodes.exports.value<int64_t>(stepsId) == 7);
    nodes.ops.maintain();
    CHECK(linkedStep == 7.0);
    CHECK(nodes.exports.value<double>(simTimeId) > initialSimTime);

    auto* gpu = NodeBuild{root, nodes}.focus<Machine::GpuDevice>().get();
    if (!gpu) {
        nodes.ops.destroyBranch(root);
        SKIP("no GPU device");
    }

    // Edit placement to place `lj` on gpu0 for part 1: dynamically rebalances atoms across parts 0..1.
    REQUIRE((progTable->size() == 7), "program table reflects all 7 pure-CPU BSP instructions");
    const ExportId placementRules = exports.find(placementNode, "rules");
    REQUIRE((placementRules != InvalidExportId && exports.kind(placementRules) == ExportKind::Table));
    exports.addTableRow(placementRules);
    const auto setPlacement = [&](int64_t row, std::string_view col, std::string_view val) {
        exports.setTableCell(placementRules, static_cast<size_t>(row), col, Value{std::string(val)});
    };
    setPlacement(1, "stage", "lj");
    setPlacement(1, "parts", "1");
    setPlacement(1, "device", "gpu0");
    const auto beforeHybrid = published(0);
    const auto hybridJob = runSteps(2);
    REQUIRE((hybridJob.completion().status() == Async::Completion::Status::Ready));
    nodes.ops.maintain();
    REQUIRE((published(0) && published(0) != beforeHybrid), "hybrid GPU/CPU steps still publish particles");

    bool sawCopy = false;
    bool sawGpuRun = false;
    for (const auto& inst : program->program().instructions) {
        if (inst.kind == Parallel::InstructionKind::Copy) sawCopy = true;
        if (inst.kind == Parallel::InstructionKind::Run && inst.device == 1) sawGpuRun = true;
    }
    REQUIRE((sawCopy && sawGpuRun), "hybrid placement generated Copy and GPU Run instructions");
    REQUIRE((progTable->size() == program->program().instructions.size()));

    // Switching integrator Verlet -> KDK rebuilds the step while preserving `interactions` under `step`,
    // and collapsing placement back to all-CPU merges atoms back to 1 BSP part (7 instructions).
    setPlacement(1, "device", "cpu0");
    REQUIRE((nodes.choices.select(slot, "KDK")), "KDK is an implementation of the slot");
    nodes.ops.maintain();
    REQUIRE((nodes.registry.find("interactions", step) == interactions),
            "interactions node stays intact across integrator replacement");
    REQUIRE((runSteps(1).completion().status() == Async::Completion::Status::Ready));
    REQUIRE((runSteps(1).completion().status() == Async::Completion::Status::Ready));
    REQUIRE((program->program().instructions.size() == 6 + 1), "KDK program rebuilds and collapses back to 7 BSP rows");

    // Scheduling lives in the global Scheduler package rather than inside ClassicMD/step.
    const auto findChildByName = [&](NodeId parent, std::string_view name) {
        for (const NodeId child : nodes.registry.children(parent))
            if (nodes.registry.require(child).name == name) return child;
        return InvalidNodeId;
    };
    REQUIRE((findChildByName(step, "planner") == InvalidNodeId), "ClassicMD/step no longer owns a local planner");
    const ExportId schedulerProgramsId = exports.find(schedulerBranch, "programs");
    const ExportId schedulerModelId = exports.find(schedulerBranch, "model");
    Lattice::Table* schedPrograms = exports.table(schedulerProgramsId);
    Lattice::Table* schedModel = exports.table(schedulerModelId);
    REQUIRE((schedPrograms != nullptr && schedModel != nullptr), "Scheduler exposes programs and model tables");

    if (!gpu->device().has(::Wgpu::Feature::Timestamps)) {
        nodes.ops.destroyBranch(root);
        SKIP("GPU timestamps are required for HEFT profiling");
    }

    REQUIRE((nodes.exports.set(policyParam, Value{"HEFT"})), "HEFT is an implementation of Scheduler/policy");
    nodes.ops.maintain();
    for (int s = 0; s < 15; ++s) {
        REQUIRE((runSteps(1).completion().status() == Async::Completion::Status::Ready));
        nodes.ops.maintain();
    }
    REQUIRE((placement->rules()[0].device == "gpu0"),
            "Scheduler HEFT automatically switches ClassicMD:Universe1/step placement from cpu0 to gpu0");
    REQUIRE((schedPrograms->rows() == 1 && schedPrograms->cell(1, 0).get<std::string>() == "active"),
            "Scheduler/programs shows active managed ClassicMD step");
    REQUIRE((schedModel->rows() > 0), "Scheduler/model records measured stage costs");

    nodes.ops.destroyBranch(root);
}
