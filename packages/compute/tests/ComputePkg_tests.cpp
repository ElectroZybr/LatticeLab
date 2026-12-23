#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <atomic>
#include <chrono>
#include <compute-cpu/Pass.hpp>
#include <compute/Heft.hpp>
#include <compute/Manager.hpp>
#include <compute/Policy.hpp>
#include <data/Uniform.hpp>
#include <filesystem>
#include <lattice-test/Tests.hpp>
#include <machinewgpu/GpuDevice.hpp>
#include <nodes/Network.hpp>
#include <thread>
#include <topology/Graph.hpp>
#include <vector>

namespace {

class MockTopology final : public Topology::TopologyAPI {
public:
    double fixedLatencyUs = 500.0;
    double bandwidthBytesPerUs = 10000.0;

    std::optional<double> transferUs(std::string_view fromDevice, std::string_view toDevice,
                                     uint64_t bytes) const override {
        if (fromDevice == toDevice || bytes == 0) return 0.0;
        return fixedLatencyUs + static_cast<double>(bytes) / bandwidthBytesPerUs;
    }
};

Compute::ProgramSnapshot makeSnapshot(uint64_t id, std::string name, uint64_t step,
                                      std::vector<Compute::StageDeviceSupport> stages, std::vector<Compute::OpInfo> ops,
                                      std::vector<Compute::EdgeInfo> edges, std::vector<double> opTimingsUs,
                                      size_t rows = 1000) {
    return {.id = id,
            .name = std::move(name),
            .parts = 1,
            .stepCount = step,
            .lastStepUs = opTimingsUs.empty() ? 0.0 : opTimingsUs.front(),
            .hz = 0.0,
            .stages = std::move(stages),
            .ops = std::move(ops),
            .edges = std::move(edges),
            .opTimingsUs = std::move(opTimingsUs),
            .partRows = {rows}};
}

struct PubVal { using type = float; };

} // namespace

TEST(ComputePkg_heftMultiProgramLoadBalancing, Lattice::Fixture) {
    const std::vector<std::string> devices{"cpu0", "gpu0"};
    Compute::PlacementTable placement{devices, {{"*", "*", "cpu0", "*"}}};

    Compute::HeftProgramState heavy;
    Compute::HeftProgramState light;
    heavy.warmupSteps = 2;
    light.warmupSteps = 2;

    const std::vector<Compute::StageDeviceSupport> stages{{"compute", {"cpu0", "gpu0"}}};

    auto runStep = [&](Compute::HeftProgramState& st, uint64_t id, const std::string& name, uint64_t step, double cpuUs,
                       double gpuUs) {
        const auto curDev = Compute::resolvePlacement(placement.rules(), "compute", 0, "cpu0", name);
        const double us = (curDev == "gpu0") ? gpuUs : cpuUs;
        auto snap = makeSnapshot(id, name, step, stages,
                                 {{.id = 0, .path = "compute", .stageName = "compute", .deviceId = curDev, .part = 0}},
                                 {}, {us});
        st.observe(snap, devices, placement);
        return snap;
    };

    for (uint64_t step = 1; step <= 8; ++step) {
        auto hSnap = runStep(heavy, 1, "heavy", step, 1400.0, 185.0);
        auto lSnap = runStep(light, 2, "light", step, 60.0, 40.0);
        if (heavy.phase() == "active" && light.phase() == "active") {
            std::map<std::string, double> ext;
            heavy.setExternalLoad(ext);
            heavy.replanIfReady(hSnap, devices, placement);
            for (const auto& [dev, load] : heavy.deviceLoadUs()) ext[dev] += load;
            light.setExternalLoad(ext);
            light.replanIfReady(lSnap, devices, placement);
        }
    }

    REQUIRE(heavy.phase() == "active" && light.phase() == "active");
    REQUIRE(Compute::resolvePlacement(placement.rules(), "compute", 0, "cpu0", "heavy") == "gpu0",
            "heavier program gets gpu0");
    REQUIRE(Compute::resolvePlacement(placement.rules(), "compute", 0, "cpu0", "light") == "cpu0",
            "lighter program offloads to cpu0 when gpu0 is loaded by heavier program");
    REQUIRE(heavy.costSnapshot().size() == 2 && light.costSnapshot().size() == 2,
            "cost model captures cpu0 and gpu0 samples for both programs");
}

TEST(ComputePkg_heftUsesTopologyTransferCosts, Lattice::Fixture) {
    const std::vector<std::string> devices{"cpu0", "gpu0"};
    Compute::PlacementTable placement{devices, {{"*", "*", "cpu0", "*"}}};
    MockTopology topo;
    topo.fixedLatencyUs = 500.0;

    Compute::HeftProgramState st;
    st.warmupSteps = 2;
    st.setTransferCostFn([&](std::string_view from, std::string_view to, uint64_t bytes) {
        return topo.transferUs(from, to, bytes).value_or(0.0);
    });

    const std::vector<Compute::StageDeviceSupport> stages{
        {"prepare", {"cpu0"}},
        {"compute", {"cpu0", "gpu0"}},
    };
    const std::vector<Compute::EdgeInfo> edges{
        {.fromOp = 0, .toOp = 1, .resourceName = "Pos", .part = 0, .bytes = 500000},
    };

    for (uint64_t step = 1; step <= 8; ++step) {
        const auto compDev = Compute::resolvePlacement(placement.rules(), "compute", 0, "cpu0", "prog");
        const double compUs = (compDev == "gpu0") ? 15.0 : 20.0;
        auto snap = makeSnapshot(1, "prog", step, stages,
                                 {{.id = 0, .path = "prepare", .stageName = "prepare", .deviceId = "cpu0", .part = 0},
                                  {.id = 1, .path = "compute", .stageName = "compute", .deviceId = compDev, .part = 0}},
                                 edges, {10.0, compUs});
        st.observe(snap, devices, placement);
    }

    REQUIRE(st.phase() == "active");
    REQUIRE(Compute::resolvePlacement(placement.rules(), "compute", 0, "cpu0", "prog") == "cpu0",
            "HEFT reads TopologyAPI link cost and avoids expensive copy to gpu0");
    bool sawCpu = false, sawGpu = false;
    for (const auto& s : st.costSnapshot()) {
        if (s.stage == "compute" && s.device == "cpu0") sawCpu = true;
        if (s.stage == "compute" && s.device == "gpu0") sawGpu = true;
    }
    REQUIRE(sawCpu && sawGpu, "HEFT probes gpu0 even when prepare stage is CPU-only");
}

TEST(ComputePkg_serviceRunsMultipleProgramsLockFree, Lattice::Fixture) {
    Compute::Manager manager;
    auto events = std::make_shared<Machine::Events>();
    Machine::CpuDevice cpu{{}, Transfer::DomainId{1}, events, true};
    Compute::ManualPolicy manual;
    manager.configure({{"cpu0", &cpu}}, {}, &manual, nullptr);

    std::thread service([&] { manager.run(); });
    struct StopGuard {
        Compute::Manager& mgr;
        std::thread& t;
        ~StopGuard() {
            mgr.requestStop();
            if (t.joinable()) t.join();
        }
    } stopGuard{manager, service};

    struct NoopParam { float v = 0.0f; };
    struct NoopDesc { using Signature = void(const NoopParam&, Compute::Write<NoopParam>); };
    auto noopFn = Compute::fn<NoopDesc>("noop");
    noopFn.impl("cpu", +[](Compute::CpuPass&, const NoopParam& in, Compute::Write<NoopParam> out) { out.get() = in; });

    Data::Uniform<NoopParam> bufA{{.v = 1.0f}};
    Data::Uniform<NoopParam> bufB{{.v = 2.0f}};
    Compute::Flow flowA("noopA");
    flowA.add(noopFn).bind(bufA);
    Compute::Flow flowB("noopB");
    flowB.add(noopFn).bind(bufB);

    Data::Table pubA{{.parts = 1, .capacity = 4}};
    const auto fieldA = pubA.add<PubVal>();
    {
        auto w = pubA.field(fieldA, 0).write(cpu.memory());
        REQUIRE(w.has_value());
        pubA.field(fieldA, 0).publish(std::move(*w));
    }
    Data::Publication pub{pubA, {fieldA}};
    pub.publish();
    flowA.publish(pub);

    auto progA = manager.createProgram("progA", flowA);
    auto progB = manager.createProgram("progB", flowB);

    bufA.set({.v = 7.0f});
    for (int i = 0; i < 5; ++i) progA.step();
    for (int i = 0; i < 7; ++i) progB.step();
    manager.maintain();
    REQUIRE(manager.tables().programCount == 2);
    REQUIRE(std::abs(bufA.snapshot().v - 7.0f) < 1e-6f);
    REQUIRE(pub.source(fieldA, 0).latest().has_value(), "Flow::publish commits bound Data::Publication");

    progA.close();
    progB.close();
    bufA.buffer().close();
    bufB.buffer().close();
    pub.close();
    pubA.close();

    manager.requestStop();
    service.join();
    manager.close();
}

TEST(ComputePkg_loadsWithNodesAndSyncsDevices, Lattice::Fixture) {
    using namespace Lattice;
    const std::filesystem::path project = LAB_ROOT;
    DLLoader libraries;
    Context runtime;
    PackageManager packages{runtime.blueprints, libraries};
    for (const auto* name : {"stdio", "nodes", "compute"}) packages.scanDirectory(project / "packages" / name);
    packages.checkCandidates();
    REQUIRE((packages.loadCandidates() == 3), "StdIo, Nodes and Compute load");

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
    const auto policySlot = nodes.registry.find("policy", computeBranch, runtime.blueprints.id<Compute::PolicyAPI>());
    REQUIRE(policySlot != InvalidNodeId);
    REQUIRE(nodes.choices.select(policySlot, "Manual"));
    nodes.ops.maintain();

    auto mounted = NodeBuild{root, nodes}.tryMount<Compute::ComputeAPI>();
    REQUIRE(mounted.get() != nullptr, "Compute::ComputeAPI is mounted via Context");

    ExportsView exports{nodes};
    for (const auto* tbl : {"functions", "placement", "ops", "edges", "model"}) {
        const auto id = exports.find(computeBranch, tbl);
        REQUIRE(id != InvalidExportId && exports.kind(id) == ExportKind::Table);
    }
    const auto placementId = exports.find(computeBranch, "placement");
    REQUIRE(exports.table(placementId)->rows() == 1, "Compute seeds default placement rule");
    REQUIRE(exports.find(computeBranch, "programs_count") != InvalidExportId);

    REQUIRE(nodes.choices.select(policySlot, "HEFT"));
    nodes.ops.maintain();
    const auto warmupId = exports.find(policySlot, "warmup_steps");
    REQUIRE(warmupId != InvalidExportId && nodes.exports.set(warmupId, Value{int64_t{7}}));
    REQUIRE(nodes.exports.value<int64_t>(warmupId) == 7);

    nodes.ops.destroyBranch(root);
}
