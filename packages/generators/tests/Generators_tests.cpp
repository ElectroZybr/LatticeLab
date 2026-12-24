#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <Lattice/kernel/ServiceAPI.hpp>
#include <cmath>
#include <filesystem>
#include <generators/Algorithms.hpp>
#include <geometry/Field.hpp>
#include <geometry/Shape.hpp>
#include <geometry/ShapeSource.hpp>
#include <lattice-test/Tests.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <nodes/Network.hpp>
#include <particledynamics/IntegratorAPI.hpp>
#include <particledynamics/ParticleSink.hpp>

using namespace Lattice;

TEST(Generators_randomHashGridAndLatticeAlgorithms, Lattice::Fixture) {
    const auto box = Geometry::Shape::box({40.0f, 40.0f, 40.0f});
    const auto space = Geometry::spaceOf(box, 0.0f);
    const Geometry::Field field(box);

    // 1. RandomFill O(N) hash-grid generates 10k non-overlapping atoms quickly.
    const auto gas =
        Generators::generateRandom(space, field, {.count = 10000, .margin = 0.5f, .speed = 2.0f, .spacing = 2.5f});
    REQUIRE(gas.size() == 10000, "O(N) spatial hash-grid places all 10000 atoms inside cube(80)");
    REQUIRE(gas.velocities.size() == gas.size() && gas.dataIds.size() == gas.size());
    glm::dvec3 vSum{0.0};
    for (const glm::vec3 v : gas.velocities) vSum += glm::dvec3(v);
    REQUIRE(glm::length(vSum) / double(gas.size()) < 1e-4, "zero-momentum thermal velocities");
    for (const glm::vec3 p : gas.positions) REQUIRE(field.distance(p) >= 0.5f - 1e-4f);

    // 2. LatticeFill (FCC) with spherical region clipped inside box.
    const auto sphere = Geometry::Shape::sphere(20.0f);
    const auto sphereSpace = Geometry::spaceOf(sphere, 0.0f);
    const Geometry::Field sphereField(sphere);
    const auto fcc = Generators::generateLattice(
        sphereSpace, sphereField,
        {.kind = Generators::LatticeKind::Fcc, .spacing = 5.0f, .margin = 0.5f, .speed = 0.5f, .drift = {3.0f, 0, 0}},
        &field);
    REQUIRE(fcc.size() > 800, "FCC lattice populates sphere of radius 20 with spacing 5");
    glm::dvec3 driftSum{0.0};
    for (const glm::vec3 v : fcc.velocities) driftSum += glm::dvec3(v);
    REQUIRE(std::fabs(driftSum.x / double(fcc.size()) - 3.0) < 1e-4, "mean velocity equals requested drift");
    for (const glm::vec3 p : fcc.positions) REQUIRE(sphereField.distance(p) >= 0.5f - 1e-4f);
}

TEST(Generators_composesWithGeometryAndClassicMdRelayout, Lattice::Fixture) {
    const std::filesystem::path project = LAB_ROOT;
    DLLoader libraries;
    Context runtime;
    PackageManager packages{runtime.blueprints, libraries};
    for (const auto* name : {"stdio", "nodes", "compute", "geometry", "classicmd", "generators", "graphics"})
        packages.scanDirectory(project / "packages" / name);
    packages.checkCandidates();
    REQUIRE(packages.loadCandidates() == 7, "all packages including Geometry and Generators load");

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
    const auto u1 = nodes.builder.add(root, runtime.blueprints.resolve("ClassicMD"), "Universe1");
    const auto integSlot =
        nodes.registry.find("integrator", u1, runtime.blueprints.id<ParticleDynamics::IntegratorAPI>());
    REQUIRE(nodes.choices.select(integSlot, "Verlet"));

    // Parametric CSG vessel under Universe1/space: Box(120) minus Sphere(15).
    const auto spaceNode = nodes.registry.find("space", u1);
    REQUIRE(spaceNode != InvalidNodeId);
    const auto boxNode = nodes.builder.add(spaceNode, runtime.blueprints.resolve("Geometry::Box"), "vessel");
    const auto holeNode = nodes.builder.add(spaceNode, runtime.blueprints.resolve("Geometry::Sphere"), "core");
    nodes.ops.maintain();

    ExportsView exports{nodes};
    REQUIRE(nodes.exports.set(exports.find(boxNode, "size"), Value{glm::vec3{120.0f, 120.0f, 120.0f}}));
    REQUIRE(nodes.exports.set(exports.find(holeNode, "radius"), Value{15.0f}));
    REQUIRE(nodes.exports.set(exports.find(holeNode, "op"), Value{std::string("subtract")}));
    nodes.ops.maintain();
    // Unqualified short blueprint names resolve unambiguously (no collision with C++ implementation classes).
    REQUIRE(runtime.blueprints.resolve("Box") == runtime.blueprints.resolve("Geometry::Box"));
    REQUIRE(runtime.blueprints.resolve("RandomFill") == runtime.blueprints.resolve("Generators::RandomFill"));
    auto shapeSource = NodeBuild{root, nodes}.tryMount<Geometry::ShapeSourceAPI>();
    REQUIRE(shapeSource.get() != nullptr && shapeSource->shapeSnapshot() != nullptr);
    {
        const Geometry::Field vesselField(shapeSource->shapeSnapshot()->program);
        REQUIRE(vesselField.distance({0.0f, 0.0f, 0.0f}) < -14.0f, "subtracted Sphere(15) carves origin in Domain");
        REQUIRE(vesselField.distance({40.0f, 0.0f, 0.0f}) > 15.0f, "Box(120) extends beyond fallback cube(100)");
    }
    REQUIRE(exports.find(spaceNode, "shape") == InvalidExportId,
            "ClassicMD/space no longer exposes a duplicate text shape param alongside Geometry::* children");

    // Seed two elements in AtomData so generators can reference them by name.
    const ExportId atomDataId = exports.find(u1, "AtomData");
    exports.addTableRow(atomDataId);
    exports.setTableCell(atomDataId, 0, "Element", Value{std::string("Ar")});
    exports.setTableCell(atomDataId, 0, "Mass", Value{39.95});
    exports.setTableCell(atomDataId, 0, "ljA0", Value{3.4});
    exports.setTableCell(atomDataId, 0, "ljEps", Value{0.0103});
    exports.addTableRow(atomDataId);
    exports.setTableCell(atomDataId, 1, "Element", Value{std::string("Cu")});
    exports.setTableCell(atomDataId, 1, "Mass", Value{63.55});
    exports.setTableCell(atomDataId, 1, "ljA0", Value{2.33});
    exports.setTableCell(atomDataId, 1, "ljEps", Value{0.409});

    // ClassicMD starts empty without Generators.
    auto sinkRef = NodeBuild{root, nodes}.tryMount<ParticleDynamics::ParticleSinkAPI>();
    REQUIRE(sinkRef.get() != nullptr && sinkRef->particleCount() == 0,
            "ClassicMD exposes ParticleSinkAPI and starts with 0 atoms");

    // Mount Graphics/Spheres on the empty universe first to verify live relayout with active readers.
    auto* gpu = NodeBuild{root, nodes}.focus<Machine::GpuDevice>().get();
    const uint64_t gpuErrorsBefore = gpu ? ::Wgpu::errorCount() : 0;
    if (gpu) {
        const auto scene = nodes.builder.add(root, runtime.blueprints.resolve("Graphics"), "main");
        REQUIRE(nodes.builder.add(scene, runtime.blueprints.resolve("Graphics::Spheres"), "atoms") != InvalidNodeId);
        REQUIRE(nodes.builder.add(scene, runtime.blueprints.resolve("Graphics::Walls"), "vessel") != InvalidNodeId);
        nodes.ops.maintain();
    }

    // Build Generators branch with a 5000-atom Ar gas (triggers Data::Table relayout > 1024!)
    // + a Cu FCC crystal inside its own child Geometry::Sphere region.
    const auto genBranch = nodes.builder.add(root, runtime.blueprints.resolve("Generators"), "scene");
    const auto gasNode = nodes.builder.add(genBranch, runtime.blueprints.resolve("Generators::RandomFill"), "gas");
    const auto crystalNode =
        nodes.builder.add(genBranch, runtime.blueprints.resolve("Generators::LatticeFill"), "crystal");
    const auto crystalRegion = nodes.builder.add(crystalNode, runtime.blueprints.resolve("Geometry::Sphere"), "region");
    nodes.ops.maintain();

    REQUIRE(nodes.exports.set(exports.find(gasNode, "count"), Value{int64_t{5000}}));
    REQUIRE(nodes.exports.set(exports.find(gasNode, "element"), Value{std::string("Ar")}));
    REQUIRE(nodes.exports.set(exports.find(gasNode, "spacing"), Value{2.5f}));
    REQUIRE(nodes.exports.set(exports.find(crystalNode, "lattice"), Value{std::string("fcc")}));
    REQUIRE(nodes.exports.set(exports.find(crystalNode, "spacing"), Value{6.0f}));
    REQUIRE(nodes.exports.set(exports.find(crystalNode, "element"), Value{std::string("Cu")}));
    REQUIRE(nodes.exports.set(exports.find(crystalRegion, "radius"), Value{25.0f}));
    REQUIRE(nodes.exports.set(exports.find(crystalRegion, "position"), Value{glm::vec3{30.0f, 0.0f, 0.0f}}));
    nodes.ops.maintain();

    // Invoke generate right from the child generator node (relayouts atoms table beyond initial 1024 capacity).
    REQUIRE(exports.find(genBranch, "particles") == InvalidExportId,
            "Generators root omits redundant read-only particles param");
    {
        ActionContext ctx{gasNode};
        nodes.exports.invoke(exports.find(gasNode, "generate"), ctx, {});
    }
    nodes.ops.maintain();
    const size_t totalGenerated = sinkRef->particleCount();
    REQUIRE(totalGenerated > 5500, "Generators replaces atoms with 5000 Ar + Cu FCC crystal (auto-relayout)");

    // Step the generated large scene cleanly on CPU (and GPU if available).
    const auto stepOnce = [&] {
        ActionContext ctx{u1};
        const std::vector<Value> args{Value{int64_t{1}}};
        nodes.exports.invoke(exports.find(u1, "run"), ctx, args);
    };
    stepOnce();
    nodes.ops.maintain();

    // Split into 2 parts, regenerate larger scene (capacity grows per half-part), then collapse 2 -> 1
    // to exercise automatic Data::Table::relayout inside Compute::rebalanceTable.
    NodeId progNode = InvalidNodeId;
    for (const NodeId c : nodes.registry.children(computeBranch))
        if (nodes.registry.require(c).name == "Universe1.step") progNode = c;
    REQUIRE(progNode != InvalidNodeId);
    const ExportId partsParamId = exports.find(progNode, "parts");
    REQUIRE(partsParamId != InvalidExportId && nodes.exports.set(partsParamId, Value{int64_t{2}}));
    nodes.ops.maintain();
    REQUIRE(nodes.exports.set(exports.find(gasNode, "count"), Value{int64_t{9000}}));
    {
        ActionContext ctx{gasNode};
        nodes.exports.invoke(exports.find(gasNode, "generate"), ctx, {});
    }
    nodes.ops.maintain();
    stepOnce();
    nodes.ops.maintain();
    REQUIRE(nodes.exports.set(partsParamId, Value{int64_t{1}}));
    stepOnce();
    nodes.ops.maintain();
    const size_t collapsedTotal = sinkRef->particleCount();
    REQUIRE(collapsedTotal > 9500, "rebalance 2 -> 1 auto-relayouts table and preserves all particles");

    if (gpu) {
        REQUIRE(nodes.exports.set(exports.find(computeBranch, "default_device"), Value{std::string("gpu0")}));
        stepOnce();
        nodes.ops.maintain();
    }

    // Apply single generator on top while Compute and ClassicMD services run on real worker threads on gpu0:
    // host-thread readback must neither deadlock nor race with Transfer::Wgpu::Transport.
    if (gpu) {
        auto* computeSvc = nodes.ops.service(computeBranch);
        auto* simSvc = nodes.ops.service(u1);
        REQUIRE(computeSvc != nullptr && simSvc != nullptr);
        computeSvc->start();
        simSvc->start();
        struct StopGuard {
            ServiceAPI* sim;
            ServiceAPI* compute;
            ~StopGuard() {
                if (sim) sim->stop();
                if (compute) compute->stop();
            }
        } guard{simSvc, computeSvc};

        stepOnce();
        nodes.ops.maintain();
        ActionContext ctx{crystalNode};
        nodes.exports.invoke(exports.find(crystalNode, "append"), ctx, {});
        nodes.ops.maintain();
        REQUIRE(sinkRef->particleCount() > collapsedTotal,
                "Generator::append appends atoms cleanly on gpu0 while worker services are active");
    } else {
        ActionContext ctx{crystalNode};
        nodes.exports.invoke(exports.find(crystalNode, "append"), ctx, {});
        nodes.ops.maintain();
        REQUIRE(sinkRef->particleCount() > collapsedTotal, "Generator::append appends atoms cleanly");
    }

    // Removing all child Geometry::ShapeNodeAPI nodes restores default cube(100) safely.
    nodes.ops.destroyBranch(boxNode);
    nodes.ops.destroyBranch(holeNode);
    nodes.ops.maintain();
    {
        const Geometry::Field fallbackField(shapeSource->shapeSnapshot()->program);
        REQUIRE(fallbackField.distance({0.0f, 0.0f, 0.0f}) > 49.0f &&
                    fallbackField.distance({55.0f, 0.0f, 0.0f}) < -4.0f,
                "removing child Geometry primitives falls back cleanly to space/shape formula");
    }

    // Clear resets to 0.
    {
        ActionContext ctx{genBranch};
        nodes.exports.invoke(exports.find(genBranch, "clear"), ctx, {});
    }
    nodes.ops.maintain();
    REQUIRE(sinkRef->particleCount() == 0);

    nodes.ops.destroyBranch(root);
    for (int i = 0; i < 32 && nodes.registry.get(root) != nullptr; ++i) nodes.ops.maintain();
    if (gpu) REQUIRE(::Wgpu::errorCount() == gpuErrorsBefore, "zero WGPU validation errors across relayout & cleanup");
}
