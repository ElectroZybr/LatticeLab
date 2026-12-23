#include <lattice-test/Tests.hpp>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <classicmd/Atoms.hpp>
#include <compute/ComputeAPI.hpp>
#include <compute/Placement.hpp>
#include <data/Publication.hpp>
#include <filesystem>
#include <geometry/ShapeSource.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <nodes/Network.hpp>
#include <particledynamics/IntegratorAPI.hpp>

using namespace Lattice;

TEST(ClassicMD_branchStepsThroughItsLoop, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    DLLoader libraries;
    Context runtime;
    PackageManager packages{runtime.blueprints, libraries};
    for (const auto* name : {"stdio", "nodes", "compute", "classicmd"})
        packages.scanDirectory(project / "packages" / name);
    packages.checkCandidates();
    REQUIRE((packages.loadCandidates() == 4), "StdIo, Nodes, Compute and ClassicMD load");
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
        SKIP(error.what());
    }

    const auto computeBranch = nodes.builder.add(root, runtime.blueprints.resolve("Compute"), "Compute");
    const auto branch = nodes.builder.add(root, runtime.blueprints.resolve("ClassicMD"), "Universe1");
    const auto step = nodes.registry.find("step", branch);
    const auto interactions = nodes.registry.find("interactions", step);
    REQUIRE((nodes.registry.find("interactions", branch) == InvalidNodeId && interactions != InvalidNodeId),
            "interactions lives inside step, not directly on branch root");
    REQUIRE((nodes.registry.find("boundary", interactions) == InvalidNodeId &&
             nodes.registry.find("forces", interactions) == InvalidNodeId),
            "no empty dummy boundary/forces nodes inside interactions");
    REQUIRE((nodes.query.collect(branch, runtime.blueprints.id<Compute::FlowSourceAPI>()).size() == 2),
            "WallLaws and LennardJonesForce are direct FlowSourceAPI children");
    REQUIRE((nodes.registry.find("placement", step) == InvalidNodeId &&
             nodes.registry.find("program", step) == InvalidNodeId),
            "ClassicMD/step no longer exposes local placement or program nodes");
    REQUIRE((nodes.registry.find("commands", branch) == InvalidNodeId),
            "ClassicMD no longer owns a private commands node");
    const auto slot = nodes.registry.find("integrator", step, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>());
    REQUIRE((nodes.choices.select(slot, "Verlet")), "Verlet is an implementation of the slot");
    nodes.ops.maintain();

    const auto runId = nodes.exports.find(branch, "run");
    const ExportId stepsId = nodes.exports.find(branch, "steps");
    const ExportId simTimeId = nodes.exports.find(branch, "sim_time");
    REQUIRE((runId != InvalidExportId && stepsId != InvalidExportId && simTimeId != InvalidExportId),
            "ClassicMD exports run, steps and sim_time on the root node");
    const auto runSteps = [&](uint64_t count) -> Async::Job {
        ActionContext ctx{branch};
        const std::vector<Value> args{Value{static_cast<int64_t>(count)}};
        nodes.exports.invoke(runId, ctx, args);
        return std::get<ActionView>(ctx.output().front()).as<Async::Job>();
    };

    REQUIRE((nodes.registry.find("publish", step) == InvalidNodeId),
            "ClassicMD/step no longer exposes a local publish branch");
    REQUIRE((nodes.factory.resolve(slot, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>()) != nullptr),
            "the slot holds the integrator");

    auto mountedCompute = NodeBuild{root, nodes}.tryMount<Compute::ComputeAPI>();
    REQUIRE((mountedCompute.get() != nullptr), "ClassicMD mounts the shared Compute::ComputeAPI");
    auto publishedRef = NodeBuild{root, nodes}.tryMount<Data::PublishedSource>();
    auto* publishedSource = publishedRef.get();
    REQUIRE((publishedSource != nullptr && publishedSource->lookup() != nullptr),
            "ClassicMD publishes Data::PublishedSource directly via Context");
    auto shapeRef = NodeBuild{root, nodes}.tryMount<Geometry::ShapeSourceAPI>();
    REQUIRE((shapeRef.get() != nullptr && shapeRef->shapeSnapshot() != nullptr),
            "ClassicMD/space publishes Geometry::ShapeSourceAPI directly without ShapePublisher");

    ExportsView exports{nodes};
    auto cellStr = [&](ExportId tblId, std::string_view col, size_t row) {
        auto* tbl = exports.table(tblId);
        const auto c = tbl->findColumn(col);
        REQUIRE(c.has_value());
        return *std::get<std::shared_ptr<std::string>>(tbl->cell(*c, row));
    };
    auto cellBool = [&](ExportId tblId, std::string_view col, size_t row) {
        auto* tbl = exports.table(tblId);
        const auto c = tbl->findColumn(col);
        REQUIRE(c.has_value());
        return std::get<bool>(tbl->cell(*c, row));
    };

    const ExportId placementId = exports.find(computeBranch, "placement");
    const ExportId opsId = exports.find(computeBranch, "ops");
    const ExportId edgesId = exports.find(computeBranch, "edges");
    REQUIRE((placementId != InvalidExportId && opsId != InvalidExportId && edgesId != InvalidExportId));
    REQUIRE((exports.table(placementId)->rows() == 1 && cellStr(placementId, "device", 0) == "cpu0"));

    const auto published = [&](size_t part = 0) {
        auto& publication = publishedSource->publication();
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
    REQUIRE((exports.table(opsId)->rows() == 6 * 2), "6 Verlet+interactions ops across 2 part slots");
    REQUIRE((exports.table(edgesId)->rows() > 0), "compiled graph exposes dependency edges");
    const ExportId atomDataId = exports.find(branch, "AtomData");
    REQUIRE((atomDataId != InvalidExportId), "ClassicMD exports AtomData table on root");
    const uint64_t atomStampBefore = exports.table(atomDataId)->stamp();
    exports.addTableRow(atomDataId);
    exports.setTableCell(atomDataId, 0, "Element", Value{std::string("H")});
    exports.setTableCell(atomDataId, 0, "Mass", Value{1.008});
    REQUIRE((exports.table(atomDataId)->rows() == 1 &&
             exports.table(atomDataId)->findRow("H") == std::optional<size_t>{0} &&
             exports.table(atomDataId)->stamp() > atomStampBefore),
            "AtomData supports addRow, cell write, findRow and Data::Table-backed stamp");
    for (const auto* tbl : {"functions", "placement", "ops", "edges", "model"})
        REQUIRE((exports.find(computeBranch, tbl) != InvalidExportId), "Compute exports centralized tables");

    CHECK(nodes.exports.value<int64_t>(stepsId) == 3);
    const double initialSimTime = nodes.exports.value<double>(simTimeId);
    CHECK(initialSimTime > 0.0);

    const ExportId dtId = nodes.exports.find(slot, "dt");
    REQUIRE(dtId != InvalidExportId, "integrator exports dt");
    REQUIRE(nodes.exports.set(dtId, Value{0.005f}));
    CHECK(std::abs(nodes.exports.value<float>(dtId) - 0.005f) < 1e-6f, "dt updates instantly on host");

    double linkedStep = -1.0;
    const ExportId linkedStepId = NodeBuild{root, nodes}.param("linkedStep", linkedStep);
    REQUIRE(nodes.exports.link(linkedStepId, stepsId));
    CHECK(linkedStep == 3.0);

    (void)runSteps(4);
    CHECK(nodes.exports.value<int64_t>(stepsId) == 7);
    nodes.ops.maintain();
    CHECK(linkedStep == 7.0);
    CHECK(std::abs(nodes.exports.value<double>(simTimeId) - (initialSimTime + 4.0 * 0.005)) < 1e-6,
          "edited dt propagates automatically via Compute without ClassicMD::sync");

    auto* gpu = NodeBuild{root, nodes}.focus<Machine::GpuDevice>().get();
    if (!gpu) {
        nodes.ops.destroyBranch(root);
        SKIP("no GPU device");
    }

    exports.addTableRow(placementId);
    const auto setPlacement = [&](size_t row, std::string_view col, std::string_view val) {
        exports.setTableCell(placementId, row, col, Value{std::string(val)});
    };
    setPlacement(1, "program", "Universe1/step");
    setPlacement(1, "stage", "lj");
    setPlacement(1, "parts", "1");
    setPlacement(1, "device", "gpu0");
    const auto beforeHybrid = published(0);
    const auto hybridJob = runSteps(2);
    REQUIRE((hybridJob.completion().status() == Async::Completion::Status::Ready));
    nodes.ops.maintain();
    REQUIRE((published(0) && published(0) != beforeHybrid), "hybrid GPU/CPU steps still publish particles");

    bool sawGpuOp = false;
    for (size_t r = 0; r < exports.table(opsId)->rows(); ++r)
        if (cellStr(opsId, "device", r) == "gpu0") sawGpuOp = true;
    bool sawCrossDomain = false;
    for (size_t r = 0; r < exports.table(edgesId)->rows(); ++r)
        if (cellBool(edgesId, "cross_domain", r)) sawCrossDomain = true;
    REQUIRE((sawGpuOp && sawCrossDomain), "hybrid placement runs lj on gpu0 and copies across domains");

    setPlacement(1, "device", "cpu0");
    REQUIRE((nodes.choices.select(slot, "KDK")), "KDK is an implementation of the slot");
    nodes.ops.maintain();
    REQUIRE((NodeBuild{root, nodes}.tryMount<Data::PublishedSource>().get() == publishedSource),
            "replacing integrator keeps the same ClassicMD Data::PublishedSource for Graphics");
    REQUIRE((nodes.registry.find("interactions", step) == interactions),
            "interactions node stays intact across integrator replacement");
    REQUIRE((runSteps(2).completion().status() == Async::Completion::Status::Ready));
    nodes.ops.maintain();
    REQUIRE((exports.table(opsId)->rows() == 6 * 2), "KDK program rebuilds on 2 part slots");
    bool allCpu = true;
    for (size_t r = 0; r < exports.table(opsId)->rows(); ++r)
        if (cellStr(opsId, "device", r) != "cpu0") allCpu = false;
    REQUIRE(allCpu, "collapsed placement returns all ops to cpu0");

    nodes.ops.destroyBranch(root);
}

TEST(ClassicMD_graphicsDecoupledMultiUniverseAndSafeRetire, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;

    // 1. Graphics loads and composes a scene without Compute or ClassicMD.
    {
        DLLoader libraries;
        Context runtime;
        PackageManager packages{runtime.blueprints, libraries};
        for (const auto* name : {"stdio", "nodes", "graphics"}) packages.scanDirectory(project / "packages" / name);
        packages.checkCandidates();
        REQUIRE((packages.loadCandidates() == 3), "Graphics loads with only StdIo + Nodes (no Compute)");
        auto& nodes = runtime.nodes;
        const auto root = nodes.factory.folder(InvalidNodeId, "root");
        NodeBuild{root, nodes}
            .emplace<Nodes::Network>(
                "network", "test", std::vector<Control::PackageVersion>{},
                [](std::string_view) { return std::string{}; }, [] { return Control::Keys::generate(); })
            .share();
        try {
            nodes.builder.add(root, runtime.blueprints.resolve("Nodes::Self"), "self");
        } catch (const std::exception& error) {
            nodes.ops.destroyBranch(root);
            SKIP(error.what());
        }
        auto* gpu = NodeBuild{root, nodes}.focus<Machine::GpuDevice>().get();
        if (gpu) {
            const auto scene = nodes.builder.add(root, runtime.blueprints.resolve("Graphics"), "main");
            REQUIRE(scene != InvalidNodeId, "Graphics scene builds without Compute package");
            nodes.ops.maintain();
        }
        nodes.ops.destroyBranch(root);
        nodes.ops.maintain();
    }

    // 2. Two ClassicMD universes expose distinct PublishedSource candidates; retiring a universe
    // cleanly retires dependent Graphics Spheres/Walls without leaks or crashes.
    {
        DLLoader libraries;
        Context runtime;
        PackageManager packages{runtime.blueprints, libraries};
        for (const auto* name : {"stdio", "nodes", "compute", "classicmd", "graphics"})
            packages.scanDirectory(project / "packages" / name);
        packages.checkCandidates();
        REQUIRE((packages.loadCandidates() == 5));
        auto& nodes = runtime.nodes;
        const auto root = nodes.factory.folder(InvalidNodeId, "root");
        NodeBuild{root, nodes}
            .emplace<Nodes::Network>(
                "network", "test", std::vector<Control::PackageVersion>{},
                [](std::string_view) { return std::string{}; }, [] { return Control::Keys::generate(); })
            .share();
        try {
            nodes.builder.add(root, runtime.blueprints.resolve("Nodes::Self"), "self");
        } catch (const std::exception& error) {
            nodes.ops.destroyBranch(root);
            SKIP(error.what());
        }
        auto* gpu = NodeBuild{root, nodes}.focus<Machine::GpuDevice>().get();
        const uint64_t errorsBefore = gpu ? ::Wgpu::errorCount() : 0;

        (void)nodes.builder.add(root, runtime.blueprints.resolve("Compute"), "Compute");
        const auto u1 = nodes.builder.add(root, runtime.blueprints.resolve("ClassicMD"), "Universe1");
        const auto u2 = nodes.builder.add(root, runtime.blueprints.resolve("ClassicMD"), "Universe2");
        REQUIRE(u1 != InvalidNodeId && u2 != InvalidNodeId);
        nodes.ops.maintain();

        // Two ClassicMD universes present distinct Universe1/Universe2 PublishedSource candidates (never silent).
        bool ambiguous = false;
        try {
            (void)NodeBuild{root, nodes}.mount<Data::PublishedSource>();
        } catch (const std::exception& err) {
            const std::string msg = err.what();
            ambiguous = msg.find("Universe1") != std::string::npos && msg.find("Universe2") != std::string::npos;
        }
        REQUIRE(ambiguous, "two ClassicMD universes present distinct Universe1/Universe2 PublishedSource candidates");

        if (gpu) {
            // Disambiguate both roles to Universe1, then mount Graphics::Spheres and Graphics::Walls.
            const auto scope = nodes.context.createScope(root);
            nodes.context.set(scope, nodes.context.role(Lattice::typeKey<Data::PublishedSource>()), u1);
            const auto u1Space = nodes.registry.find("space", u1);
            REQUIRE(u1Space != InvalidNodeId);
            nodes.context.set(scope, nodes.context.role(Lattice::typeKey<Geometry::ShapeSourceAPI>()), u1Space);

            const auto scene = nodes.builder.add(root, runtime.blueprints.resolve("Graphics"), "main");
            const auto spheres = nodes.builder.add(scene, runtime.blueprints.resolve("Graphics::Spheres"), "atoms");
            const auto walls = nodes.builder.add(scene, runtime.blueprints.resolve("Graphics::Walls"), "vessel");
            REQUIRE(spheres != InvalidNodeId && walls != InvalidNodeId,
                    "Graphics Spheres and Walls mount ClassicMD directly via PublishedSource and ShapeSourceAPI");
            nodes.ops.maintain();

            // Retiring Universe1 cleanly retires dependent Spheres & Walls while Universe2 stays intact.
            nodes.ops.destroyBranch(u1);
            for (int i = 0; i < 16 && nodes.registry.get(u1) != nullptr; ++i) nodes.ops.maintain();
            REQUIRE(nodes.registry.get(u1) == nullptr, "Universe1 retires cleanly after dependent Graphics nodes");
            REQUIRE(nodes.registry.get(spheres) == nullptr && nodes.registry.get(walls) == nullptr,
                    "dependent Spheres and Walls retire alongside their provider");
            REQUIRE((NodeBuild{root, nodes}.tryMount<Data::PublishedSource>().get() != nullptr),
                    "Universe2 remains uniquely mounted after Universe1 retires");
        }

        nodes.ops.destroyBranch(root);
        for (int i = 0; i < 16 && nodes.registry.get(root) != nullptr; ++i) nodes.ops.maintain();
        if (gpu) REQUIRE(::Wgpu::errorCount() == errorsBefore, "zero WGPU validation errors across retire");
    }
}
