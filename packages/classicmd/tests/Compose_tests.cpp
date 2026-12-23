#include <lattice-test/Tests.hpp>
#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <Lattice/kernel/ServiceAPI.hpp>
#include <atomic>
#include <chrono>
#include <classicmd/Atoms.hpp>
#include <compute/ComputeAPI.hpp>
#include <compute/Placement.hpp>
#include <data/Publication.hpp>
#include <filesystem>
#include <geometry/ShapeSource.hpp>
#include <machine/CpuDevice.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <nodes/Network.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <thread>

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
    REQUIRE((nodes.registry.find("step", branch) == InvalidNodeId),
            "ClassicMD no longer wraps interactions/integrator in an empty step folder");
    const auto interactions = nodes.registry.find("interactions", branch);
    REQUIRE((interactions != InvalidNodeId), "interactions lives directly under ClassicMD root");
    REQUIRE((nodes.registry.find("boundary", interactions) == InvalidNodeId &&
             nodes.registry.find("forces", interactions) == InvalidNodeId),
            "no empty dummy boundary/forces nodes inside interactions");
    REQUIRE((nodes.query.collect(branch, runtime.blueprints.id<Compute::FlowSourceAPI>()).size() == 2),
            "WallLaws and LennardJonesForce are direct FlowSourceAPI children");
    REQUIRE((nodes.registry.find("placement", branch) == InvalidNodeId &&
             nodes.registry.find("program", branch) == InvalidNodeId &&
             nodes.registry.find("publish", branch) == InvalidNodeId &&
             nodes.registry.find("commands", branch) == InvalidNodeId),
            "ClassicMD no longer exposes local placement, program, publish, or private commands nodes");
    const auto slot =
        nodes.registry.find("integrator", branch, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>());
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
    const ExportId devicesId = exports.find(computeBranch, "devices");
    const ExportId kernelsId = exports.find(computeBranch, "kernels");
    REQUIRE((placementId != InvalidExportId && devicesId != InvalidExportId && kernelsId != InvalidExportId));
    REQUIRE((exports.table(placementId)->rows() == 1 && cellStr(placementId, "device", 0) == "cpu0"));
    REQUIRE((exports.table(devicesId)->rows() >= 1 && exports.table(kernelsId)->rows() >= 8),
            "Compute exposes connected devices and registered kernels");
    REQUIRE((exports.find(computeBranch, "programs") == InvalidExportId &&
             exports.find(computeBranch, "functions") == InvalidExportId &&
             exports.find(computeBranch, "edges") == InvalidExportId &&
             exports.find(computeBranch, "model") == InvalidExportId),
            "per-program stats/functions/edges live on Program child nodes and model lives on HEFT");

    const auto atomsNode = nodes.registry.find("atoms", branch, runtime.blueprints.id<ClassicMD::Atoms>());
    REQUIRE(atomsNode != InvalidNodeId);
    const ExportId atomsRowsId = exports.find(atomsNode, "rows");
    REQUIRE((atomsRowsId != InvalidExportId && exports.table(atomsRowsId)->rows() == 1000 &&
             exports.table(atomsRowsId)->column(0).name() == "part" &&
             exports.table(atomsRowsId)->column(1).name() == "x"),
            "ClassicMD/atoms exposes multi-part Data::Table via Data::Cpu::TableView");
    {
        std::vector<std::byte> bin;
        uint64_t binStamp = 0;
        REQUIRE(exports.table(atomsRowsId)->readBinaryWindow({.firstRow = 0, .rowCount = 32}, bin, binStamp) &&
                    !bin.empty() && binStamp != 0,
                "atoms/rows supports binary window streaming");
    }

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

    const auto findProgramChild = [&](std::string_view name) {
        for (const NodeId child : nodes.registry.children(computeBranch))
            if (nodes.registry.require(child).name == name) return child;
        return InvalidNodeId;
    };
    const NodeId progNode = findProgramChild("Universe1.step");
    REQUIRE(progNode != InvalidNodeId, "Compute creates a dedicated child node per active program");
    const ExportId partsId = exports.find(progNode, "parts");
    const ExportId dataId = exports.find(progNode, "data");
    const ExportId fnsId = exports.find(progNode, "functions");
    const ExportId edgesId = exports.find(progNode, "edges");
    REQUIRE((partsId != InvalidExportId && dataId != InvalidExportId && fnsId != InvalidExportId &&
             edgesId != InvalidExportId));
    REQUIRE((exports.table(partsId)->rows() == 2), "program node exposes all part slots");
    REQUIRE((exports.table(dataId)->rows() >= 6), "program node exposes bound data resources table");
    {
        auto* dataTbl = exports.table(dataId);
        const auto maxBufCol = dataTbl->findColumn("max_buffers");
        const auto buffersCol = dataTbl->findColumn("buffers");
        const auto memCol = dataTbl->findColumn("mem_bytes");
        REQUIRE(maxBufCol && buffersCol && memCol);
        std::optional<size_t> posRow;
        for (size_t r = 0; r < dataTbl->rows(); ++r) {
            if (cellStr(dataId, "name", r) == "Pos") {
                posRow = r;
                REQUIRE((cellStr(dataId, "kind", r) == "table" && cellStr(dataId, "type", r) == "f32x3" &&
                         cellStr(dataId, "access", r) == "rw" && cellStr(dataId, "device", r) == "cpu0" &&
                         std::get<int64_t>(dataTbl->cell(*buffersCol, r)) >= 1 &&
                         std::get<int64_t>(dataTbl->cell(*maxBufCol, r)) == 8 &&
                         std::get<int64_t>(dataTbl->cell(*memCol, r)) > 0),
                        "Program/data exposes Pos type, kind, access, residency and buffer pool metrics");
                break;
            }
        }
        REQUIRE(posRow.has_value());
        exports.setTableCell(dataId, *posRow, "max_buffers", Value{int64_t{6}});
        REQUIRE(std::get<int64_t>(exports.table(dataId)->cell(*maxBufCol, *posRow)) == 6,
                "editing Program/data max_buffers updates the underlying Transfer::Versions pool limit");
        bool rejectedZero = false;
        try {
            exports.setTableCell(dataId, *posRow, "max_buffers", Value{int64_t{0}});
        } catch (const std::exception&) { rejectedZero = true; }
        REQUIRE(rejectedZero, "Program/data max_buffers rejects non-positive limits");
    }
    REQUIRE((exports.table(fnsId)->rows() == 4),
            "only 4 active functions compile on 1 active part (no empty part 1, no inactive wrap/wall_force)");
    REQUIRE((exports.table(fnsId)->findColumn("kind").has_value() &&
             exports.table(fnsId)->findColumn("start_us").has_value() &&
             exports.table(fnsId)->findColumn("end_us").has_value() &&
             exports.table(fnsId)->findColumn("dur_us").has_value() &&
             !exports.table(fnsId)->findColumn("in_place").has_value()),
            "functions table exposes kind and [start_us, end_us, dur_us] ranges without in_place column");
    bool sawCleanLjPath = false;
    bool sawPositiveFnDur = false;
    const auto startCol = *exports.table(fnsId)->findColumn("start_us");
    const auto endCol = *exports.table(fnsId)->findColumn("end_us");
    const auto durCol = *exports.table(fnsId)->findColumn("dur_us");
    for (size_t r = 0; r < exports.table(fnsId)->rows(); ++r) {
        REQUIRE(cellStr(fnsId, "kind", r) == "run");
        const auto p = cellStr(fnsId, "path", r);
        REQUIRE(p != "interactions/boundaries/wrap" && p != "interactions/boundaries/wall_force",
                "inactive boundary laws are omitted from the compiled flow");
        if (p == "interactions/lj") sawCleanLjPath = true;
        const double s = std::get<double>(exports.table(fnsId)->cell(startCol, r));
        const double e = std::get<double>(exports.table(fnsId)->cell(endCol, r));
        const double d = std::get<double>(exports.table(fnsId)->cell(durCol, r));
        REQUIRE(s >= 0.0 && e >= s && d >= 0.0, "function timing span is monotonic");
        if (d > 0.0) sawPositiveFnDur = true;
    }
    REQUIRE(sawCleanLjPath, "LennardJonesForce path is clean 'interactions/lj' without lj/lj duplicate");
    REQUIRE(sawPositiveFnDur, "CPU per-function timing ranges are measured automatically without toggling timings");
    REQUIRE((exports.table(edgesId)->rows() > 0), "program node exposes dependency edges");

    // Switching WallLaws::law dynamically updates the compiled flow to the active boundary function.
    const auto spaceNode = nodes.registry.find("space", branch);
    NodeId lawsNode = InvalidNodeId;
    for (const NodeId c : nodes.registry.children(spaceNode))
        if (nodes.registry.require(c).name == "laws") lawsNode = c;
    REQUIRE(lawsNode != InvalidNodeId);
    const auto lawId = exports.find(lawsNode, "law");
    REQUIRE(nodes.exports.set(lawId, Value{std::string("soft")}));
    REQUIRE(runSteps(1).completion().status() == Async::Completion::Status::Ready);
    nodes.ops.maintain();
    bool sawWallForce = false;
    for (size_t r = 0; r < exports.table(fnsId)->rows(); ++r)
        if (cellStr(fnsId, "path", r) == "interactions/boundaries/wall_force") sawWallForce = true;
    REQUIRE(sawWallForce && exports.table(fnsId)->rows() == 4, "soft law swaps walls -> wall_force in the active flow");
    REQUIRE(nodes.exports.set(lawId, Value{std::string("hard")}));
    REQUIRE(runSteps(1).completion().status() == Async::Completion::Status::Ready);
    nodes.ops.maintain();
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

    CHECK(nodes.exports.value<int64_t>(stepsId) == 5);
    const double initialSimTime = nodes.exports.value<double>(simTimeId);
    CHECK(initialSimTime > 0.0);

    const ExportId dtId = nodes.exports.find(slot, "dt");
    REQUIRE(dtId != InvalidExportId, "integrator exports dt");
    REQUIRE(nodes.exports.set(dtId, Value{0.005f}));
    CHECK(std::abs(nodes.exports.value<float>(dtId) - 0.005f) < 1e-6f, "dt updates instantly on host");

    double linkedStep = -1.0;
    const ExportId linkedStepId = NodeBuild{root, nodes}.param("linkedStep", linkedStep);
    REQUIRE(nodes.exports.link(linkedStepId, stepsId));
    CHECK(linkedStep == 5.0);

    (void)runSteps(4);
    CHECK(nodes.exports.value<int64_t>(stepsId) == 9);
    nodes.ops.maintain();
    CHECK(linkedStep == 9.0);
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

    // atoms/rows still reads all 1000 atoms cleanly across hybrid CPU/GPU parts without deadlocking.
    for (int t = 0; t < 8 && exports.table(atomsRowsId)->rows() != 1000; ++t) nodes.ops.maintain();
    REQUIRE(exports.table(atomsRowsId)->rows() == 1000, "atoms/rows stitches hybrid CPU+GPU parts");
    {
        const auto rowsWin = exports.table(atomsRowsId)->readRows({.firstRow = 0, .rowCount = 4});
        REQUIRE(rowsWin.size() == 4);
    }

    bool sawGpuFn = false;
    bool sawGpuDur = false;
    bool sawCopyOp = false;
    bool sawCopyDur = false;
    size_t runOpsCount = 0;
    for (size_t r = 0; r < exports.table(fnsId)->rows(); ++r) {
        const auto kind = cellStr(fnsId, "kind", r);
        const double s = std::get<double>(exports.table(fnsId)->cell(startCol, r));
        const double e = std::get<double>(exports.table(fnsId)->cell(endCol, r));
        const double d = std::get<double>(exports.table(fnsId)->cell(durCol, r));
        REQUIRE(s >= 0.0 && e >= s && d >= 0.0);
        if (kind == "run") ++runOpsCount;
        if (kind == "copy") {
            sawCopyOp = true;
            if (d > 0.0) sawCopyDur = true;
        }
        if (cellStr(fnsId, "device", r) == "gpu0") {
            sawGpuFn = true;
            if (d > 0.0) sawGpuDur = true;
        }
    }
    bool sawCrossDomain = false;
    for (size_t r = 0; r < exports.table(edgesId)->rows(); ++r)
        if (cellBool(edgesId, "cross_domain", r)) sawCrossDomain = true;
    REQUIRE((runOpsCount == 4 * 2 && sawCopyOp),
            "hybrid split compiles 4x2 run ops plus explicit copy ops for cpu0 <-> gpu0 transfers");
    REQUIRE((sawGpuFn && sawGpuDur && sawCopyDur && sawCrossDomain),
            "hybrid placement runs lj on gpu0, exposes explicit copy ops, and records GPU + copy timing spans");

    setPlacement(1, "device", "cpu0");
    REQUIRE((nodes.choices.select(slot, "KDK")), "KDK is an implementation of the slot");
    nodes.ops.maintain();
    REQUIRE((findProgramChild("Universe1.step") == progNode),
            "Program child node stays intact with the same NodeId across integrator replacement");
    REQUIRE((NodeBuild{root, nodes}.tryMount<Data::PublishedSource>().get() == publishedSource),
            "replacing integrator keeps the same ClassicMD Data::PublishedSource for Graphics");
    REQUIRE((nodes.registry.find("interactions", branch) == interactions),
            "interactions node stays intact across integrator replacement");
    REQUIRE((runSteps(2).completion().status() == Async::Completion::Status::Ready));
    nodes.ops.maintain();
    REQUIRE((exports.table(fnsId)->rows() == 4),
            "collapsed placement compiles 4 active KDK functions on 1 active part");
    bool allCpu = true;
    for (size_t r = 0; r < exports.table(fnsId)->rows(); ++r)
        if (cellStr(fnsId, "device", r) != "cpu0") allCpu = false;
    REQUIRE(allCpu, "collapsed placement returns all functions to cpu0");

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

        const auto computeBranch = nodes.builder.add(root, runtime.blueprints.resolve("Compute"), "Compute");
        const auto u1 = nodes.builder.add(root, runtime.blueprints.resolve("ClassicMD"), "Universe1");
        const auto u2 = nodes.builder.add(root, runtime.blueprints.resolve("ClassicMD"), "Universe2");
        REQUIRE(u1 != InvalidNodeId && u2 != InvalidNodeId);
        const auto stepOnce = [&](NodeId u) {
            const auto sl =
                nodes.registry.find("integrator", u, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>());
            REQUIRE(nodes.choices.select(sl, "Verlet"));
            nodes.ops.maintain();
            ActionContext ctx{u};
            const std::vector<Value> args{Value{int64_t{1}}};
            nodes.exports.invoke(nodes.exports.find(u, "run"), ctx, args);
        };
        stepOnce(u1);
        stepOnce(u2);
        nodes.ops.maintain();
        const auto hasProgramChild = [&](std::string_view name) {
            for (const NodeId child : nodes.registry.children(computeBranch))
                if (nodes.registry.require(child).name == name) return true;
            return false;
        };
        REQUIRE(hasProgramChild("Universe1.step") && hasProgramChild("Universe2.step"),
                "Compute spawns one child Program node per active simulation");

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
            nodes.ops.maintain();
            REQUIRE(!hasProgramChild("Universe1.step") && hasProgramChild("Universe2.step"),
                    "Compute removes Program:Universe1.step on retire while keeping Universe2.step");
        }

        nodes.ops.destroyBranch(root);
        for (int i = 0; i < 16 && nodes.registry.get(root) != nullptr; ++i) nodes.ops.maintain();
        if (gpu) REQUIRE(::Wgpu::errorCount() == errorsBefore, "zero WGPU validation errors across retire");
    }
}

TEST(ClassicMD_heftRunsConcurrentlyWithHostGpuServeAndSpheres, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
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
            "network", "test", std::vector<Control::PackageVersion>{}, [](std::string_view) { return std::string{}; },
            [] { return Control::Keys::generate(); })
        .share();
    try {
        nodes.builder.add(root, runtime.blueprints.resolve("Nodes::Self"), "self");
    } catch (const std::exception& error) {
        nodes.ops.destroyBranch(root);
        SKIP(error.what());
    }
    auto* gpu = NodeBuild{root, nodes}.focus<Machine::GpuDevice>().get();
    if (!gpu) {
        nodes.ops.destroyBranch(root);
        SKIP("no GPU device");
    }
    const uint64_t errorsBefore = ::Wgpu::errorCount();

    const auto computeBranch = nodes.builder.add(root, runtime.blueprints.resolve("Compute"), "Compute");
    const auto findChildByName = [&](NodeId parent, std::string_view name) {
        for (const NodeId child : nodes.registry.children(parent))
            if (nodes.registry.require(child).name == name) return child;
        return InvalidNodeId;
    };
    const auto policySlot = findChildByName(computeBranch, "policy");
    REQUIRE(policySlot != InvalidNodeId);
    const auto u1 = nodes.builder.add(root, runtime.blueprints.resolve("ClassicMD"), "Universe1");
    const auto integSlot =
        nodes.registry.find("integrator", u1, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>());
    REQUIRE(nodes.choices.select(integSlot, "Verlet"));
    const auto scene = nodes.builder.add(root, runtime.blueprints.resolve("Graphics"), "main");
    const auto spheres = nodes.builder.add(scene, runtime.blueprints.resolve("Graphics::Spheres"), "atoms");
    REQUIRE(spheres != InvalidNodeId);
    nodes.ops.maintain();

    // Start Compute and ClassicMD services on real worker threads, then switch Manual -> HEFT
    // while the host thread continuously serves Nodes/GPU transport and reads atoms/rows.
    auto* computeSvc = nodes.ops.service(computeBranch);
    auto* simSvc = nodes.ops.service(u1);
    REQUIRE(computeSvc != nullptr && simSvc != nullptr);
    computeSvc->start();
    simSvc->start();
    struct StopServices {
        ServiceAPI* sim;
        ServiceAPI* compute;
        ~StopServices() {
            if (sim) sim->stop();
            if (compute) compute->stop();
        }
    } stopGuard{simSvc, computeSvc};

    ExportsView exports{nodes};
    const auto atomsNode = nodes.registry.find("atoms", u1, runtime.blueprints.id<ClassicMD::Atoms>());
    const ExportId atomsRowsId = exports.find(atomsNode, "rows");
    const ExportId runId = nodes.exports.find(u1, "run");
    const NodeId progNode = findChildByName(computeBranch, "Universe1.step");
    REQUIRE(progNode != InvalidNodeId);

    REQUIRE(nodes.choices.select(policySlot, "HEFT"));
    nodes.ops.maintain();
    const ExportId warmupId = exports.find(policySlot, "warmup_steps");
    REQUIRE(warmupId != InvalidExportId && nodes.exports.set(warmupId, Value{int64_t{3}}));

    ActionContext ctx{u1};
    const std::vector<Value> args{Value{int64_t{30}}};
    nodes.exports.invoke(runId, ctx, args);
    auto job = std::get<ActionView>(ctx.output().front()).as<Async::Job>();

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (job.completion().status() == Async::Completion::Status::Pending &&
           std::chrono::steady_clock::now() < deadline) {
        nodes.ops.maintain();
        (void)exports.table(atomsRowsId)->rows();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(job.completion().status() == Async::Completion::Status::Ready,
            "HEFT completes 30 steps on worker threads without GPU transport thread clash or hang");
    REQUIRE(computeSvc->status().read().state != Status::State::Failed &&
                simSvc->status().read().state != Status::State::Failed,
            "neither Compute nor ClassicMD service threw during concurrent HEFT + GPU serve");
    nodes.ops.maintain();
    REQUIRE(nodes.exports.value<std::string>(exports.find(progNode, "phase")) == "active",
            "HEFT finishes cpu0+gpu0 warmup and transitions to active");
    const ExportId modelId = exports.find(policySlot, "model");
    REQUIRE(modelId != InvalidExportId && exports.table(modelId)->rows() >= 4,
            "HEFT cost model records cpu0 and gpu0 stage samples");

    simSvc->stop();
    computeSvc->stop();
    stopGuard.sim = nullptr;
    stopGuard.compute = nullptr;
    nodes.ops.destroyBranch(root);
    for (int i = 0; i < 32 && nodes.registry.get(root) != nullptr; ++i) nodes.ops.maintain();
    REQUIRE(::Wgpu::errorCount() == errorsBefore, "zero WGPU validation errors across multithreaded HEFT run");
}
