#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <algorithm>
#include <lattice-test/Tests.hpp>
#include <limits>
#include <map>
#include <parallel/Planner.hpp>
#include <scheduler/Manager.hpp>
#include <scheduler/Tables.hpp>
#include <topology/Graph.hpp>
#include <typeindex>
#include <vector>

namespace {

struct Pos {
    struct X {
        using type = float;
        static constexpr std::string_view name = "x";
    };
    using Columns = std::tuple<X>;
};
struct Force {
    struct X {
        using type = float;
        static constexpr std::string_view name = "fx";
    };
    using Columns = std::tuple<X>;
};

Parallel::StageAccess rwAccess(std::vector<Parallel::Name> reads, std::vector<Parallel::Name> writes) {
    return {.reads = std::move(reads), .writes = std::move(writes), .reach = Parallel::Reach::Rows};
}

class MockSchedulable final : public Parallel::SchedulableAPI {
public:
    MockSchedulable(std::vector<std::string> devices, std::vector<Parallel::PlannerStageInfo> stages,
                    std::map<std::type_index, uint64_t> fieldBytes,
                    std::vector<std::pair<double, double>> stageUsPerDev)
        : placement_(devices), devices_(std::move(devices)), stages_(std::move(stages)),
          fieldBytes_(std::move(fieldBytes)), stageUsPerDev_(std::move(stageUsPerDev)) {}

    bool latestSnapshot(Snapshot& out) const override {
        if (!hasSnap_) return false;
        out = snap_;
        return true;
    }
    void setWantFreshTimings(bool want) noexcept override { wantFresh_ = want; }
    void setObserver(Observer observer) override { observer_ = std::move(observer); }
    Parallel::PlacementTable* placementTable() noexcept override { return &placement_; }
    bool hasObserver() const noexcept { return static_cast<bool>(observer_); }

    void step(size_t totalRows = 1000) {
        const auto rules = placement_.rules();
        std::vector<Parallel::StageBuildSpec> specs;
        specs.reserve(stages_.size());
        for (const auto& st : stages_) {
            const std::string devName = Parallel::resolvePlacement(rules, st.name, 0, devices_.front());
            uint32_t devIdx = 0;
            for (uint32_t d = 0; d < devices_.size(); ++d)
                if (devices_[d] == devName) devIdx = d;
            specs.push_back({.name = st.name, .access = st.access, .partDevices = {devIdx}});
        }
        const auto prog = Parallel::build(specs, 1, Parallel::BuildContext{.activeParts = {0u}});
        std::vector<double> timings(prog.instructions.size(), 10.0);
        for (size_t k = 0; k < prog.instructions.size(); ++k) {
            const auto& inst = prog.instructions[k];
            if (inst.kind == Parallel::InstructionKind::Run) {
                const auto& [cpuUs, gpuUs] = stageUsPerDev_[inst.stage];
                timings[k] = (inst.device == 0u) ? cpuUs : gpuUs;
            }
        }
        const std::vector<size_t> partRows{totalRows};
        snap_ = Snapshot{
            .stepSequence = ++stepSeq_,
            .partRows = partRows,
            .totalRows = totalRows,
            .deviceNames = devices_,
            .stages = stages_,
            .fieldBufferBytes = fieldBytes_,
            .program = prog,
            .instructionTimingsUs = timings,
            .gpuTimingsFresh = true,
        };
        hasSnap_ = true;
        if (observer_) {
            const Parallel::StepObservation obs{
                .partRows = partRows,
                .totalRows = totalRows,
                .deviceNames = devices_,
                .stages = stages_,
                .fieldBufferBytes = &fieldBytes_,
                .program = &prog,
                .instructionTimingsUs = timings,
                .gpuTimingsFresh = true,
            };
            observer_(obs, placement_);
        }
    }

private:
    Parallel::PlacementTable placement_;
    std::vector<std::string> devices_;
    std::vector<Parallel::PlannerStageInfo> stages_;
    std::map<std::type_index, uint64_t> fieldBytes_;
    std::vector<std::pair<double, double>> stageUsPerDev_;
    uint64_t stepSeq_ = 0;
    Snapshot snap_;
    bool hasSnap_ = false;
    bool wantFresh_ = false;
    Observer observer_;
};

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

} // namespace

TEST(Scheduler_multiProgramLoadBalancing, Lattice::Fixture) {
    Lattice::Context runtime;
    auto& nodes = runtime.nodes;
    const auto root = nodes.factory.folder(Lattice::InvalidNodeId, "Root");

    const std::vector<std::string> devices{"cpu0", "gpu0"};
    const std::vector<Parallel::PlannerStageInfo> stages{
        {.name = "compute",
         .access = rwAccess(Parallel::fields<Pos>(), Parallel::fields<Force>()),
         .supportedDevices = {0u, 1u}},
    };
    const std::map<std::type_index, uint64_t> bytes{{typeid(Pos), 16384}, {typeid(Force), 16384}};

    auto heavyBuild = Lattice::NodeBuild{root, nodes}.emplace<MockSchedulable, Parallel::SchedulableAPI>(
        "heavy", devices, stages, bytes, std::vector<std::pair<double, double>>{{1400.0, 185.0}});
    auto lightBuild = Lattice::NodeBuild{root, nodes}.emplace<MockSchedulable, Parallel::SchedulableAPI>(
        "light", devices, stages, bytes, std::vector<std::pair<double, double>>{{60.0, 40.0}});

    auto schedNode = nodes.factory.folder(root, "Scheduler");
    auto programsTable = Lattice::NodeBuild{schedNode, nodes}.emplace<Scheduler::ProgramsTable>("programs");
    auto modelTable = Lattice::NodeBuild{schedNode, nodes}.emplace<Scheduler::ModelTable>("model");
    auto manager = Lattice::NodeBuild{schedNode, nodes}.construct<Scheduler::Manager>(programsTable, modelTable);
    manager->setPrograms({{heavyBuild.id(), "heavy", heavyBuild.get()}, {lightBuild.id(), "light", lightBuild.get()}});
    manager.onMaintain(&Scheduler::Manager::maintain);
    manager.onRetire(&Scheduler::Manager::close);

    auto manualNode = Lattice::NodeBuild{schedNode, nodes}.emplace<Scheduler::ManualPolicy, Scheduler::PolicyAPI>("policy");
    const Lattice::NodeId manualId = manualNode.id();
    manager->setPolicy(manualNode.get());

    heavyBuild->step();
    lightBuild->step();
    nodes.ops.maintain();
    REQUIRE(programsTable->rows() == 2 && programsTable->cell(1, 0).get<std::string>() == "manual",
            "Manual mode lists both SchedulableAPI programs without detaching manual control");
    REQUIRE(modelTable->rows() == 0);

    nodes.ops.destroyBranch(manualId);
    auto heftNode = Lattice::NodeBuild{schedNode, nodes}.emplace<Scheduler::HeftPolicy, Scheduler::PolicyAPI>("policy");
    const Lattice::NodeId heftId = heftNode.id();
    heftNode->warmupSteps = 2;
    heftNode->replanInterval = 20;
    heftNode->hysteresis = 0.15;
    manager->setPolicy(heftNode.get());
    nodes.ops.maintain();
    for (int i = 0; i < 8; ++i) {
        heavyBuild->step();
        lightBuild->step();
        nodes.ops.maintain();
    }

    REQUIRE(Parallel::resolvePlacement(heavyBuild->placementTable()->rules(), "compute", 0, "cpu0") == "gpu0",
            "Heavier program gets gpu0");
    REQUIRE(Parallel::resolvePlacement(lightBuild->placementTable()->rules(), "compute", 0, "cpu0") == "cpu0",
            "Lighter program is offloaded to cpu0 when gpu0 is loaded by heavier program");
    REQUIRE(programsTable->rows() == 2);
    REQUIRE(programsTable->cell(1, 0).get<std::string>() == "active" &&
            programsTable->cell(1, 1).get<std::string>() == "active");
    REQUIRE(modelTable->rows() == 4, "ModelTable captures cpu0 and gpu0 cost entries for both programs");

    // Switching back to Manual clears observers and model table cleanly.
    nodes.ops.destroyBranch(heftId);
    auto manualAgain =
        Lattice::NodeBuild{schedNode, nodes}.emplace<Scheduler::ManualPolicy, Scheduler::PolicyAPI>("policy");
    manager->setPolicy(manualAgain.get());
    nodes.ops.maintain();
    REQUIRE(!heavyBuild->hasObserver() && !lightBuild->hasObserver());
    REQUIRE(modelTable->rows() == 0);

    nodes.ops.destroyBranch(root);
}

TEST(Scheduler_usesTopologyTransferCosts, Lattice::Fixture) {
    Lattice::Context runtime;
    auto& nodes = runtime.nodes;
    const auto root = nodes.factory.folder(Lattice::InvalidNodeId, "Root");

    auto topoBuild = Lattice::NodeBuild{root, nodes}.emplace<MockTopology, Topology::TopologyAPI>("topology");
    topoBuild->fixedLatencyUs = 500.0;

    const std::vector<std::string> devices{"cpu0", "gpu0"};
    // `prepare` runs only on cpu0 (10 us); `compute` is 5 us faster on gpu0 (15 vs 20),
    // so with default 10 us Copy it would move or stay, and with 500 us Topology cost it must stay on cpu0.
    const std::vector<Parallel::PlannerStageInfo> stages{
        {.name = "prepare",
         .access = rwAccess(Parallel::fields<Force>(), Parallel::fields<Pos>()),
         .supportedDevices = {0u}},
        {.name = "compute",
         .access = rwAccess(Parallel::fields<Pos>(), Parallel::fields<Force>()),
         .supportedDevices = {0u, 1u}},
    };
    const std::map<std::type_index, uint64_t> bytes{{typeid(Pos), 500000}, {typeid(Force), 500000}};
    auto progBuild = Lattice::NodeBuild{root, nodes}.emplace<MockSchedulable, Parallel::SchedulableAPI>(
        "prog", devices, stages, bytes, std::vector<std::pair<double, double>>{{10.0, 10.0}, {20.0, 15.0}});

    auto schedNode = nodes.factory.folder(root, "Scheduler");
    auto programsTable = Lattice::NodeBuild{schedNode, nodes}.emplace<Scheduler::ProgramsTable>("programs");
    auto modelTable = Lattice::NodeBuild{schedNode, nodes}.emplace<Scheduler::ModelTable>("model");
    auto manager = Lattice::NodeBuild{schedNode, nodes}.construct<Scheduler::Manager>(programsTable, modelTable);
    manager->setPrograms({{progBuild.id(), "prog", progBuild.get()}});
    manager->setTopology(topoBuild.get());
    manager.onMaintain(&Scheduler::Manager::maintain);
    manager.onRetire(&Scheduler::Manager::close);

    auto heftNode = Lattice::NodeBuild{schedNode, nodes}.emplace<Scheduler::HeftPolicy, Scheduler::PolicyAPI>("policy");
    heftNode->warmupSteps = 2;
    heftNode->replanInterval = 20;
    manager->setPolicy(heftNode.get());
    nodes.ops.maintain();

    for (int i = 0; i < 8; ++i) {
        progBuild->step();
        nodes.ops.maintain();
    }

    REQUIRE(programsTable->rows() == 1 && programsTable->cell(1, 0).get<std::string>() == "active");
    REQUIRE(Parallel::resolvePlacement(progBuild->placementTable()->rules(), "compute", 0, "cpu0") == "cpu0",
            "Scheduler reads TopologyAPI link cost and avoids expensive copy to gpu0");

    nodes.ops.destroyBranch(root);
}
