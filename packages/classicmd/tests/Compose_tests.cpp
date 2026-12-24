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
#include <particledynamics/ParticleSink.hpp>
#include <thread>

using namespace Lattice;

namespace {

ParticleDynamics::ParticleBatch makeTestBatch(size_t count) {
    ParticleDynamics::ParticleBatch batch;
    batch.positions.reserve(count);
    batch.velocities.reserve(count);
    batch.dataIds.assign(count, 0u);
    const size_t side = 10;
    for (size_t i = 0; i < count; ++i) {
        const float x = -40.0f + 8.0f * float(i % side);
        const float y = -40.0f + 8.0f * float((i / side) % side);
        const float z = -40.0f + 8.0f * float((i / (side * side)) % side);
        batch.positions.emplace_back(x, y, z);
        batch.velocities.emplace_back(0.5f * float((i % 3) - 1), 0.5f * float(((i / 3) % 3) - 1), 0.25f);
    }
    return batch;
}

} // namespace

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
    REQUIRE((nodes.query.collect(branch, runtime.blueprints.id<Compute::FunctionSourceAPI>()).size() == 2),
            "WallLaws and LennardJonesForce are direct FunctionSourceAPI children");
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
    const ExportId pausedId = nodes.exports.find(branch, "paused");
    const ExportId unlimitedId = nodes.exports.find(branch, "unlimited");
    const ExportId rateId = nodes.exports.find(branch, "rate");
    REQUIRE((runId != InvalidExportId && stepsId != InvalidExportId && simTimeId != InvalidExportId &&
             pausedId != InvalidExportId && unlimitedId != InvalidExportId && rateId != InvalidExportId),
            "ClassicMD exports run, steps, sim_time, paused, unlimited and rate on the root node");
    REQUIRE((nodes.exports.value<bool>(pausedId) == false && nodes.exports.value<bool>(unlimitedId) == false &&
             nodes.exports.value<double>(rateId) == 60.0),
            "default pacing is unpaused, limited and 60 Hz");
    REQUIRE((nodes.exports.set(pausedId, true) && nodes.exports.value<bool>(pausedId) == true &&
             nodes.exports.set(pausedId, false) && nodes.exports.set(unlimitedId, true) &&
             nodes.exports.value<bool>(unlimitedId) == true && nodes.exports.set(unlimitedId, false) &&
             nodes.exports.set(rateId, 10000.0) && nodes.exports.value<double>(rateId) == 10000.0 &&
             !nodes.exports.set(rateId, 0.0)),
            "pacing exports accept valid values and reject out-of-range rate");
    REQUIRE((ExportsView{nodes}.setRange(rateId, ParamRange{Value{0.01}, Value{50000.0}}, Value{25000.0}).ok() &&
             nodes.exports.value<double>(rateId) == 25000.0 && ExportsView{nodes}.resetRange(rateId, Value{60.0}).ok()),
            "rate range can be expanded via setRange without hidden clamping");
    const TreeView tree{nodes};
    const auto relPath = tree.path(branch).substr(tree.path(root).size());
    REQUIRE((relPath == "/ClassicMD:Universe1"), "ClassicMD node path matches ParamSettings target convention");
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

    const ExportId defaultDevId = exports.find(computeBranch, "default_device");
    const ExportId devicesId = exports.find(computeBranch, "devices");
    const ExportId kernelsId = exports.find(computeBranch, "kernels");
    REQUIRE((defaultDevId != InvalidExportId && devicesId != InvalidExportId && kernelsId != InvalidExportId));
    REQUIRE(exports.find(computeBranch, "placement") == InvalidExportId,
            "string-DSL placement table was removed from Compute root");
    REQUIRE(nodes.exports.value<std::string>(defaultDevId) == "cpu0");
    REQUIRE((exports.table(devicesId)->rows() >= 1 && exports.table(kernelsId)->rows() >= 8),
            "Compute exposes connected devices and registered kernels");
    REQUIRE((exports.table(kernelsId)->findColumn("module").has_value() &&
             exports.table(kernelsId)->findColumn("function").has_value() &&
             exports.table(kernelsId)->findColumn("backend").has_value() &&
             exports.table(kernelsId)->findColumn("variant").has_value() &&
             !exports.table(kernelsId)->findColumn("priority").has_value()),
            "kernels splits module and function and hides internal priority");
    REQUIRE(
        (!cellStr(kernelsId, "module", 0).empty() && cellStr(kernelsId, "function", 0).find("::") == std::string::npos),
        "kernels splits opKey on :: into clean module and function columns");
    REQUIRE((exports.find(computeBranch, "programs") == InvalidExportId &&
             exports.find(computeBranch, "functions") == InvalidExportId &&
             exports.find(computeBranch, "edges") == InvalidExportId &&
             exports.find(computeBranch, "model") == InvalidExportId),
            "per-program stats/functions/edges live on Program child nodes and model lives on HEFT");

    const auto atomsNode = nodes.registry.find("atoms", branch, runtime.blueprints.id<ClassicMD::Atoms>());
    REQUIRE(atomsNode != InvalidNodeId);
    const ExportId atomsRowsId = exports.find(atomsNode, "rows");
    auto sinkRef = NodeBuild{root, nodes}.tryMount<ParticleDynamics::ParticleSinkAPI>();
    REQUIRE((sinkRef.get() != nullptr && sinkRef->particleCount() == 0 && exports.table(atomsRowsId)->rows() == 0),
            "ClassicMD starts empty and exposes ParticleSinkAPI");
    sinkRef->replaceParticles(makeTestBatch(1000));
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
    const ExportId partsParamId = exports.find(progNode, "parts");
    REQUIRE((partsParamId != InvalidExportId && exports.kind(partsParamId) == ExportKind::Param &&
             nodes.exports.value<int64_t>(partsParamId) == 1),
            "Program exposes editable parts parameter (not redundant parts table)");
    const ExportId dataId = exports.find(progNode, "data");
    const ExportId fnsId = exports.find(progNode, "functions");
    const ExportId triggersId = exports.find(progNode, "triggers");
    const ExportId edgesId = exports.find(progNode, "edges");
    REQUIRE((dataId != InvalidExportId && fnsId != InvalidExportId && triggersId != InvalidExportId &&
             edgesId != InvalidExportId));
    REQUIRE((exports.table(dataId)->rows() >= 6), "program node exposes bound data resources table");
    REQUIRE((!exports.table(dataId)->findColumn("access").has_value() &&
             !exports.table(dataId)->findColumn("resident").has_value() &&
             !exports.table(dataId)->findColumn("bytes").has_value() &&
             !exports.table(dataId)->findColumn("device").has_value() &&
             !exports.table(dataId)->findColumn("in_use").has_value() &&
             !exports.table(dataId)->findColumn("max_buffers").has_value() &&
             exports.table(edgesId)->findColumn("access").has_value() &&
             !exports.table(edgesId)->findColumn("cross_domain").has_value()),
            "data omits device/in_use/max_buffers/access/resident/bytes; edges has short access and no cross_domain");
    {
        auto* dataTbl = exports.table(dataId);
        const auto partCol = dataTbl->findColumn("part");
        const auto rowsCol = dataTbl->findColumn("rows");
        const auto versionCol = dataTbl->findColumn("version");
        const auto domainsCol = dataTbl->findColumn("domains");
        const auto buffersCol = dataTbl->findColumn("buffers");
        const auto memCol = dataTbl->findColumn("mem_bytes");
        REQUIRE(partCol && rowsCol && versionCol && domainsCol && buffersCol && memCol);
        bool sawPos = false, sawInvMass = false, sawDataId = false, sawElMass = false, sawElLj = false,
             sawLjConfig = false, sawLjPair = false, sawInstruction = false, sawMaterial = false;
        size_t posSlots = 0;
        for (size_t r = 0; r < dataTbl->rows(); ++r) {
            const auto name = cellStr(dataId, "name", r);
            REQUIRE(name != "Array", "Data::Array slots expose element type name, not generic Array");
            REQUIRE(name != "ElementVisual" && name != "ElementMeta",
                    "visual and meta lookup fields are not bound into the physics program");
            if (name == "Pos") {
                ++posSlots;
                REQUIRE(std::get<int64_t>(dataTbl->cell(*partCol, r)) == 0 &&
                            std::get<int64_t>(dataTbl->cell(*rowsCol, r)) == 1000,
                        "empty part 1 Pos slot is not bound or allocated when parts == 1");
                sawPos = (cellStr(dataId, "kind", r) == "table" && cellStr(dataId, "type", r) == "f32x3" &&
                          std::get<int64_t>(dataTbl->cell(*versionCol, r)) >= 3 &&
                          std::get<int64_t>(dataTbl->cell(*domainsCol, r)) == 1 &&
                          std::get<int64_t>(dataTbl->cell(*buffersCol, r)) >= 1 &&
                          std::get<int64_t>(dataTbl->cell(*memCol, r)) > 0);
            }
            if (name == "DataId") sawDataId = (cellStr(dataId, "type", r) == "u32");
            // 1 from empty init + 1 from replaceParticles + 1 from sync_mass on step 1; skipped on steps 2..3.
            if (name == "InvMass") sawInvMass = (std::get<int64_t>(dataTbl->cell(*versionCol, r)) == 3);
            if (name == "ElementMass") sawElMass = (cellStr(dataId, "kind", r) == "table");
            if (name == "ElementLj") sawElLj = (cellStr(dataId, "kind", r) == "table");
            if (name == "LjConfig") sawLjConfig = (cellStr(dataId, "kind", r) == "uniform");
            if (name == "LjPair")
                sawLjPair = (cellStr(dataId, "kind", r) == "tensor" && cellStr(dataId, "type", r) == "LjPair" &&
                             std::get<int64_t>(dataTbl->cell(*rowsCol, r)) == 128 * 128 &&
                             std::get<int64_t>(dataTbl->cell(*versionCol, r)) == 1);
            if (name == "Instruction")
                sawInstruction =
                    (cellStr(dataId, "kind", r) == "array" && cellStr(dataId, "type", r) == "Instruction" &&
                     std::get<int64_t>(dataTbl->cell(*rowsCol, r)) >= 1);
            if (name == "Material")
                sawMaterial = (cellStr(dataId, "kind", r) == "array" && cellStr(dataId, "type", r) == "Material" &&
                               std::get<int64_t>(dataTbl->cell(*rowsCol, r)) >= 1);
        }
        REQUIRE(posSlots == 1 && sawPos && sawDataId && sawInvMass && sawElMass && sawElLj && sawLjConfig &&
                sawLjPair && sawInstruction && sawMaterial);
        bool sawShortAccess = false;
        for (size_t r = 0; r < exports.table(edgesId)->rows(); ++r) {
            const auto acc = cellStr(edgesId, "access", r);
            REQUIRE((acc == "r" || acc == "rw" || acc == "in" || acc == "w" || acc == "re"));
            if (acc == "rw") sawShortAccess = true;
        }
        REQUIRE(sawShortAccess, "edges expose compact access codes (r, rw, in, w, re)");
    }
    REQUIRE((exports.table(fnsId)->rows() == 4),
            "4 regular step functions compile on 1 active part (predict, walls, lj, correct)");
    const auto findTriggerRow = [&](std::string_view name, int64_t part = 0) -> std::optional<size_t> {
        auto* tbl = exports.table(triggersId);
        const auto partCol = *tbl->findColumn("part");
        for (size_t r = 0; r < tbl->rows(); ++r)
            if (cellStr(triggersId, "name", r) == name && std::get<int64_t>(tbl->cell(partCol, r)) == part) return r;
        return std::nullopt;
    };
    const auto triggerFires = [&](std::string_view name, int64_t part = 0) -> int64_t {
        const auto row = findTriggerRow(name, part);
        REQUIRE(row.has_value());
        auto* tbl = exports.table(triggersId);
        return std::get<int64_t>(tbl->cell(*tbl->findColumn("fires"), *row));
    };
    REQUIRE(exports.table(triggersId)->rows() == 2,
            "Program/triggers exposes sync_mass and mix_lj separately from regular functions");
    for (const auto* trigName : {"sync_mass", "mix_lj"}) {
        const auto row = findTriggerRow(trigName, 0);
        REQUIRE(row.has_value());
        REQUIRE(cellStr(triggersId, "condition", *row) == "on_change" &&
                cellStr(triggersId, "device", *row) == "cpu0" && triggerFires(trigName, 0) == 1);
    }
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
        const auto p = cellStr(fnsId, "name", r);
        REQUIRE(p != "wrap" && p != "wall_force" && p != "sync_mass" && p != "mix_lj" &&
                    p.find('/') == std::string::npos,
                "function names are short and omit inactive boundary laws and conditional triggers");
        if (p == "lj") sawCleanLjPath = true;
        const double s = std::get<double>(exports.table(fnsId)->cell(startCol, r));
        const double e = std::get<double>(exports.table(fnsId)->cell(endCol, r));
        const double d = std::get<double>(exports.table(fnsId)->cell(durCol, r));
        REQUIRE(s >= 0.0 && e >= s && d >= 0.0, "function timing span is monotonic");
        if (d > 0.0) sawPositiveFnDur = true;
    }
    REQUIRE(sawCleanLjPath, "LennardJonesForce function name is clean 'lj'");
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
        if (cellStr(fnsId, "name", r) == "wall_force") sawWallForce = true;
    REQUIRE(sawWallForce && exports.table(fnsId)->rows() == 4, "soft law swaps walls -> wall_force in the active flow");
    REQUIRE(nodes.exports.set(lawId, Value{std::string("hard")}));
    REQUIRE(runSteps(1).completion().status() == Async::Completion::Status::Ready);
    nodes.ops.maintain();
    const auto dataVersion = [&](std::string_view slotName) -> int64_t {
        auto* tbl = exports.table(dataId);
        const auto vCol = *tbl->findColumn("version");
        for (size_t r = 0; r < tbl->rows(); ++r)
            if (cellStr(dataId, "name", r) == slotName) return std::get<int64_t>(tbl->cell(vCol, r));
        return -1;
    };
    const ExportId atomDataId = exports.find(branch, "AtomData");
    REQUIRE((atomDataId != InvalidExportId), "ClassicMD exports AtomData table on root");
    const uint64_t atomStampBefore = exports.table(atomDataId)->stamp();
    const int64_t invMassVerBefore = dataVersion("InvMass");
    const int64_t ljPairVerBefore = dataVersion("LjPair");
    exports.addTableRow(atomDataId);
    exports.setTableCell(atomDataId, 0, "Element", Value{std::string("H")});
    exports.setTableCell(atomDataId, 0, "Mass", Value{2.0});
    exports.setTableCell(atomDataId, 0, "ljA0", Value{2.4});
    exports.setTableCell(atomDataId, 0, "ljEps", Value{0.03});
    REQUIRE((exports.table(atomDataId)->rows() == 1 &&
             exports.table(atomDataId)->findRow("H") == std::optional<size_t>{0} &&
             exports.table(atomDataId)->stamp() > atomStampBefore),
            "AtomData supports addRow, cell write, findRow and stamp");
    REQUIRE(runSteps(2).completion().status() == Async::Completion::Status::Ready);
    nodes.ops.maintain();
    const int64_t invMassAfterPhys = dataVersion("InvMass");
    const int64_t ljPairAfterPhys = dataVersion("LjPair");
    REQUIRE(invMassAfterPhys == invMassVerBefore + 1 && ljPairAfterPhys == ljPairVerBefore + 1 &&
                triggerFires("sync_mass") == 2 && triggerFires("mix_lj") == 2,
            "editing Mass/LJ wakes sync_mass and mix_lj triggers exactly once across 2 steps");

    // Visual-only edit must not wake sync_mass or mix_lj.
    exports.setTableCell(atomDataId, 0, "Radius", Value{2.5});
    REQUIRE(runSteps(2).completion().status() == Async::Completion::Status::Ready);
    nodes.ops.maintain();
    REQUIRE(dataVersion("InvMass") == invMassAfterPhys && dataVersion("LjPair") == ljPairAfterPhys &&
                triggerFires("sync_mass") == 2 && triggerFires("mix_lj") == 2,
            "editing Radius publishes only ElementVisual and never wakes physics triggers");

    CHECK(nodes.exports.value<int64_t>(stepsId) == 9);
    const double initialSimTime = nodes.exports.value<double>(simTimeId);
    CHECK(initialSimTime > 0.0);

    const ExportId dtId = nodes.exports.find(slot, "dt");
    REQUIRE(dtId != InvalidExportId, "integrator exports dt");
    REQUIRE(nodes.exports.set(dtId, Value{0.005f}));
    CHECK(std::abs(nodes.exports.value<float>(dtId) - 0.005f) < 1e-6f, "dt updates instantly on host");

    double linkedStep = -1.0;
    const ExportId linkedStepId = NodeBuild{root, nodes}.param("linkedStep", linkedStep);
    REQUIRE(nodes.exports.link(linkedStepId, stepsId));
    CHECK(linkedStep == 9.0);

    (void)runSteps(4);
    CHECK(nodes.exports.value<int64_t>(stepsId) == 13);
    nodes.ops.maintain();
    CHECK(linkedStep == 13.0);
    CHECK(std::abs(nodes.exports.value<double>(simTimeId) - (initialSimTime + 4.0 * 0.005)) < 1e-6,
          "edited dt propagates automatically via Compute without ClassicMD::sync");

    auto* gpu = NodeBuild{root, nodes}.focus<Machine::GpuDevice>().get();
    if (!gpu) {
        nodes.ops.destroyBranch(root);
        SKIP("no GPU device");
    }

    // Split program into 2 parts directly on the Program node, then move lj part 1 to gpu0 on the functions table.
    REQUIRE(!nodes.exports.set(partsParamId, Value{int64_t{3}}), "parts > max slots is rejected");
    REQUIRE(nodes.exports.set(partsParamId, Value{int64_t{2}}), "Program/parts splits program into 2 active parts");
    nodes.ops.maintain();
    REQUIRE((nodes.exports.value<int64_t>(partsParamId) == 2 && exports.table(fnsId)->rows() == 8 &&
             exports.table(triggersId)->rows() == 3),
            "setting parts=2 compiles 4x2 regular ops and 3 triggers (sync_mass#0, sync_mass#1, mix_lj#0)");

    const auto fnPartCol = *exports.table(fnsId)->findColumn("part");
    std::optional<size_t> ljPart1Row;
    for (size_t r = 0; r < exports.table(fnsId)->rows(); ++r) {
        if (cellStr(fnsId, "name", r) == "lj" && std::get<int64_t>(exports.table(fnsId)->cell(fnPartCol, r)) == 1)
            ljPart1Row = r;
    }
    REQUIRE(ljPart1Row.has_value());
    exports.setTableCell(fnsId, *ljPart1Row, "device", Value{std::string("gpu0")});
    nodes.ops.maintain();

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
    std::optional<size_t> copyRow;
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
            if (!copyRow) copyRow = r;
            if (d > 0.0) sawCopyDur = true;
        }
        if (cellStr(fnsId, "device", r) == "gpu0") {
            sawGpuFn = true;
            if (d > 0.0) sawGpuDur = true;
        }
    }
    REQUIRE((runOpsCount == 8 && sawCopyOp && copyRow.has_value()),
            "hybrid split compiles 4x2 regular run ops plus explicit copy ops");
    REQUIRE((sawGpuFn && sawGpuDur && sawCopyDur),
            "hybrid placement runs lj on gpu0, exposes explicit copy ops, and records GPU + copy timing spans");
    bool copyRejected = false;
    try {
        exports.setTableCell(fnsId, *copyRow, "device", Value{std::string("cpu0")});
    } catch (const std::exception&) { copyRejected = true; }
    REQUIRE(copyRejected, "editing device on a copy row is rejected");

    // Switching default_device to gpu0 with parts=1 moves regular ops and auto-colocated triggers to gpu0,
    // releases unused cpu0 Pos/Vel/Force pools, and supports explicit trigger device override back to cpu0.
    REQUIRE(nodes.exports.set(partsParamId, Value{int64_t{1}}));
    REQUIRE(nodes.exports.set(defaultDevId, Value{std::string("gpu0")}));
    REQUIRE((runSteps(2).completion().status() == Async::Completion::Status::Ready));
    nodes.ops.maintain();
    {
        const auto syncRow = findTriggerRow("sync_mass", 0);
        const auto mixRow = findTriggerRow("mix_lj", 0);
        REQUIRE(syncRow && mixRow);
        REQUIRE(cellStr(triggersId, "device", *syncRow) == "gpu0" && cellStr(triggersId, "device", *mixRow) == "gpu0",
                "triggers auto-colocate with their gpu0 consumers");
        exports.setTableCell(triggersId, *mixRow, "device", Value{std::string("cpu0")});
        nodes.ops.maintain();
        REQUIRE(cellStr(triggersId, "device", *findTriggerRow("mix_lj", 0)) == "cpu0",
                "Program/triggers device override pins mix_lj to cpu0 without snapping back");
        REQUIRE(runSteps(1).completion().status() == Async::Completion::Status::Ready);
        nodes.ops.maintain();
    }
    {
        auto* dataTbl = exports.table(dataId);
        const auto domainsCol = *dataTbl->findColumn("domains");
        size_t gpuSingleDomainWritable = 0;
        for (size_t r = 0; r < dataTbl->rows(); ++r) {
            const auto name = cellStr(dataId, "name", r);
            if (name == "Pos" || name == "Vel" || name == "Force") {
                REQUIRE(std::get<int64_t>(dataTbl->cell(domainsCol, r)) == 1,
                        "idle startup cpu0 buffers on Pos/Vel/Force are freed after switching to gpu0");
                ++gpuSingleDomainWritable;
            }
        }
        REQUIRE(gpuSingleDomainWritable == 3);
    }

    REQUIRE(nodes.exports.set(defaultDevId, Value{std::string("cpu0")}));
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
            "collapsed placement compiles 4 regular KDK functions on 1 active part");
    bool allCpu = true;
    for (size_t r = 0; r < exports.table(fnsId)->rows(); ++r)
        if (cellStr(fnsId, "device", r) != "cpu0") allCpu = false;
    REQUIRE(allCpu, "collapsed placement returns all functions to cpu0");

    // Pinning 3 external ReadLeases on Pos (simulating Graphics render pass + Input + Gate)
    // automatically grows the pool instead of throwing `no free buffer to write 'Pos'`.
    {
        auto& pub = publishedSource->publication();
        const auto posField = pub.fields().front();
        std::vector<Transfer::ReadLease> pinned;
        for (int i = 0; i < 3; ++i) {
            if (auto snap = pub.source(posField, 0).latest()) pinned.push_back(snap->read());
            REQUIRE(runSteps(1).completion().status() == Async::Completion::Status::Ready,
                    "Compute auto-grows buffer pool when external readers hold multiple Pos versions");
        }
        pinned.clear();
    }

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
    auto sinkRef = NodeBuild{root, nodes}.tryMount<ParticleDynamics::ParticleSinkAPI>();
    REQUIRE(sinkRef.get() != nullptr);
    sinkRef->replaceParticles(makeTestBatch(1000));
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
    const ExportId atomDataId = exports.find(u1, "AtomData");
    REQUIRE(atomDataId != InvalidExportId);
    bool editedLive = false;
    while (job.completion().status() == Async::Completion::Status::Pending &&
           std::chrono::steady_clock::now() < deadline) {
        nodes.ops.maintain();
        if (!editedLive) {
            exports.addTableRow(atomDataId);
            exports.setTableCell(atomDataId, 0, "Element", Value{std::string("Z")});
            exports.setTableCell(atomDataId, 0, "Mass", Value{1.0});
            exports.setTableCell(atomDataId, 0, "ljA0", Value{2.0});
            exports.setTableCell(atomDataId, 0, "ljEps", Value{1.0});
            editedLive = true;
        }
        (void)exports.table(atomsRowsId)->readRows({.firstRow = 0, .rowCount = 4});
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
    {
        auto* modelTbl = exports.table(modelId);
        const auto stageCol = *modelTbl->findColumn("stage");
        for (size_t r = 0; r < modelTbl->rows(); ++r) {
            const auto& stage = *std::get<std::shared_ptr<std::string>>(modelTbl->cell(stageCol, r));
            REQUIRE(stage != "sync_mass" && stage != "mix_lj",
                    "HEFT profiles only regular step stages and excludes conditional triggers");
        }
    }

    simSvc->stop();
    computeSvc->stop();
    stopGuard.sim = nullptr;
    stopGuard.compute = nullptr;
    nodes.ops.destroyBranch(root);
    for (int i = 0; i < 32 && nodes.registry.get(root) != nullptr; ++i) nodes.ops.maintain();
    REQUIRE(::Wgpu::errorCount() == errorsBefore, "zero WGPU validation errors across multithreaded HEFT run");
}
