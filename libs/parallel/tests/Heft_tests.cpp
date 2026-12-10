#include <algorithm>
#include <cmath>
#include <lattice-test/Tests.hpp>
#include <limits>
#include <map>
#include <parallel/Heft.hpp>
#include <parallel/Planner.hpp>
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

Parallel::StageAccess rwAccess(std::vector<Parallel::Name> reads, std::vector<Parallel::Name> writes,
                               Parallel::Reach reach = Parallel::Reach::Rows) {
    return {.reads = std::move(reads), .writes = std::move(writes), .reach = reach};
}

} // namespace

TEST(Parallel_heft_syntheticHeterogeneous, Lattice::Fixture) {
    // Pipeline of 3 tasks across 2 heterogeneous devices:
    // T0: cpu=100, gpu=20  -> gpu wins (0..20)
    // T1: cpu=15,  gpu=80  -> after T0 (xfer gpu->cpu = 5 => ready=25), cpu finishes at 40 vs gpu 100 -> cpu wins
    // (25..40) T2: cpu=120, gpu=10  -> after T1 (xfer cpu->gpu = 5 => ready=45), gpu finishes at 55 vs cpu 160 -> gpu
    // wins (45..55)
    Parallel::HeftInput input;
    input.deviceCount = 2;
    input.tasks = {
        {.stage = 0, .part = 0, .stageName = "t0", .execUs = {100.0, 20.0}},
        {.stage = 1, .part = 0, .stageName = "t1", .execUs = {15.0, 80.0}},
        {.stage = 2, .part = 0, .stageName = "t2", .execUs = {120.0, 10.0}},
    };
    input.edges = {{.from = 0, .to = 1, .bytes = 50000}, {.from = 1, .to = 2, .bytes = 50000}};
    input.transferUs = [](uint32_t from, uint32_t to, uint64_t bytes) { return from == to || bytes == 0 ? 0.0 : 5.0; };

    const auto res = Parallel::planHeft(input);
    REQUIRE(res.deviceOf.size() == 3);
    REQUIRE(res.deviceOf[0] == 1u && res.deviceOf[1] == 0u && res.deviceOf[2] == 1u,
            "HEFT selects the heterogeneous optimal assignment (gpu, cpu, gpu)");
    REQUIRE(std::abs(res.makespanUs - 55.0) < 1e-6, "HEFT computes exact heterogeneous makespan (55 us)");

    // Schedule intervals on each device never overlap and respect edge precedence.
    std::vector<std::vector<Parallel::HeftScheduleEntry>> perDev(2);
    for (const auto& entry : res.schedule) perDev[entry.device].push_back(entry);
    for (auto& list : perDev) {
        std::ranges::sort(list, {}, &Parallel::HeftScheduleEntry::startUs);
        for (size_t i = 1; i < list.size(); ++i)
            REQUIRE(list[i].startUs >= list[i - 1].finishUs - 1e-9, "per-device schedule intervals are disjoint");
    }
}

TEST(Parallel_heft_communicationKeepsLocal, Lattice::Fixture) {
    // T0 runs only on cpu0 (10 us). T1 is slightly faster on gpu0 (15 us vs 20 us),
    // but transferring Pos across PCIe costs 50 us => T1 stays on cpu0 (total 30 us vs 75 us).
    Parallel::HeftInput input;
    input.deviceCount = 2;
    input.tasks = {
        {.stage = 0, .part = 0, .stageName = "prepare", .execUs = {10.0, std::numeric_limits<double>::infinity()}},
        {.stage = 1, .part = 0, .stageName = "compute", .execUs = {20.0, 15.0}},
    };
    input.edges = {{.from = 0, .to = 1, .bytes = 500000}};
    input.transferUs = [](uint32_t from, uint32_t to, uint64_t bytes) {
        return (from == to || bytes == 0) ? 0.0 : 50.0;
    };

    const auto res = Parallel::planHeft(input);
    REQUIRE(res.deviceOf[0] == 0u && res.deviceOf[1] == 0u,
            "HEFT keeps producer and consumer on cpu0 when transfer outweighs compute gain");
    REQUIRE(std::abs(res.makespanUs - 30.0) < 1e-6);
}

TEST(Parallel_heft_parallelSplitAcrossEqualDevices, Lattice::Fixture) {
    // Symmetric devices (cpu0 == gpu0 speed) and very cheap communication:
    // 1 part takes 1000 us; 2 equal parts run ~500 us each in parallel (~515 us << 1000 us).
    const std::vector<std::string> deviceNames{"cpu0", "gpu0"};
    const std::vector<Parallel::PlannerStageInfo> stageInfos{
        {.name = "heavy",
         .access = rwAccess(Parallel::fields<Pos>(), Parallel::fields<Force>()),
         .barrierReads = {},
         .publishReads = {},
         .supportedDevices = {0u, 1u}},
    };
    const std::vector<Parallel::StageBuildSpec> singleSpecs{
        {.name = "heavy", .access = stageInfos[0].access, .partDevices = {0u}},
    };
    const std::map<std::type_index, uint64_t> fieldBytes{
        {typeid(Pos), 16384},
        {typeid(Force), 16384},
    };

    Parallel::PlacementTable placement{deviceNames};
    Parallel::HeftPlanner planner;
    planner.warmupSteps = 2;
    planner.replanInterval = 20;
    planner.setTransferCostFn([](uint32_t from, uint32_t to, uint64_t) { return from == to ? 0.0 : 2.0; });

    for (int step = 0; step < 10; ++step) {
        const auto curRules = placement.rules();
        const uint32_t dev0 = (Parallel::resolvePlacement(curRules, "heavy", 0, "cpu0") == "gpu0") ? 1u : 0u;
        const uint32_t dev1 = (Parallel::resolvePlacement(curRules, "heavy", 1, "cpu0") == "gpu0") ? 1u : 0u;
        const bool multi = dev0 != dev1;
        const size_t parts = multi ? 2u : 1u;
        std::vector<size_t> partRows = multi ? std::vector<size_t>{500, 500} : std::vector<size_t>{1000, 0};
        std::vector<Parallel::StageBuildSpec> specs = singleSpecs;
        specs[0].partDevices = multi ? std::vector<uint32_t>{dev0, dev1} : std::vector<uint32_t>{dev0};
        Parallel::BuildContext ctx;
        ctx.activeParts = multi ? std::vector<uint32_t>{0u, 1u} : std::vector<uint32_t>{0u};
        const auto prog = Parallel::build(specs, parts, ctx);
        const std::vector<double> timings(prog.instructions.size(), multi ? 502.5 : 1000.0);

        const Parallel::StepObservation obs{.partRows = partRows,
                                            .totalRows = 1000,
                                            .deviceNames = deviceNames,
                                            .stages = stageInfos,
                                            .fieldBufferBytes = &fieldBytes,
                                            .program = &prog,
                                            .instructionTimingsUs = timings,
                                            .gpuTimingsFresh = true};
        planner.observe(obs, placement);
        if (planner.phase() == "active") break;
    }

    REQUIRE(planner.phase() == "active", "HEFT reaches active state after probing equal devices");
    const auto finalRules = placement.rules();
    const std::string p0 = Parallel::resolvePlacement(finalRules, "heavy", 0, "cpu0");
    const std::string p1 = Parallel::resolvePlacement(finalRules, "heavy", 1, "cpu0");
    REQUIRE(p0 != p1, "HEFT splits heavy equal-speed stage across cpu0 and gpu0");
    REQUIRE(planner.predictedUs() < 600.0);
}

TEST(Parallel_heft_fastGpuPicksSinglePartBsp, Lattice::Fixture) {
    // ClassicMD-like profile: gpu0 is ~7x faster than cpu0 on `lj`, while light stages are ~5 us.
    // 1-part all-GPU BSP (~195 us) beats 2-part hybrid (~700 + copy + 100 us) and all-CPU (~1400 us).
    const std::vector<std::string> deviceNames{"cpu0", "gpu0"};
    const std::vector<Parallel::PlannerStageInfo> stageInfos{
        {.name = "predict",
         .access = rwAccess(Parallel::fields<Pos>(), Parallel::fields<Pos>()),
         .supportedDevices = {0u, 1u}},
        {.name = "lj",
         .access = rwAccess(Parallel::fields<Pos>(), Parallel::fields<Force>(), Parallel::Reach::All),
         .supportedDevices = {0u, 1u}},
    };
    const std::map<std::type_index, uint64_t> fieldBytes{
        {typeid(Pos), 16384},
        {typeid(Force), 16384},
    };

    Parallel::PlacementTable placement{deviceNames};
    Parallel::HeftPlanner planner;
    planner.warmupSteps = 3;
    planner.replanInterval = 50;

    for (int step = 0; step < 15; ++step) {
        const auto curRules = placement.rules();
        const uint32_t dPred = (Parallel::resolvePlacement(curRules, "predict", 0, "cpu0") == "gpu0") ? 1u : 0u;
        const uint32_t dLj = (Parallel::resolvePlacement(curRules, "lj", 0, "cpu0") == "gpu0") ? 1u : 0u;
        std::vector<Parallel::StageBuildSpec> specs{
            {.name = "predict", .access = stageInfos[0].access, .partDevices = {dPred}},
            {.name = "lj", .access = stageInfos[1].access, .partDevices = {dLj}},
        };
        const auto prog = Parallel::build(specs, 1, Parallel::BuildContext{.activeParts = {0u}});
        std::vector<double> timings(prog.instructions.size(), 12.0);
        for (size_t k = 0; k < prog.instructions.size(); ++k) {
            const auto& inst = prog.instructions[k];
            if (inst.kind != Parallel::InstructionKind::Run) continue;
            if (inst.stage == 0) timings[k] = (inst.device == 0u) ? 3.0 : 5.0;
            if (inst.stage == 1) timings[k] = (inst.device == 0u) ? 1400.0 : 185.0;
        }
        const std::vector<size_t> partRows{1000, 0};
        const Parallel::StepObservation obs{.partRows = partRows,
                                            .totalRows = 1000,
                                            .deviceNames = deviceNames,
                                            .stages = stageInfos,
                                            .fieldBufferBytes = &fieldBytes,
                                            .program = &prog,
                                            .instructionTimingsUs = timings,
                                            .gpuTimingsFresh = true};
        planner.observe(obs, placement);
        if (planner.phase() == "active") break;
    }

    REQUIRE(planner.phase() == "active");
    const auto rules = placement.rules();
    REQUIRE(rules.size() == 1 && rules[0] == (Parallel::PlacementRule{"*", "*", "gpu0"}),
            "HEFT selects clean 1-part all-GPU BSP when GPU dominates");
}

TEST(Parallel_heft_hysteresisPreventsThrashing, Lattice::Fixture) {
    const std::vector<std::string> deviceNames{"cpu0", "gpu0"};
    const std::vector<Parallel::PlannerStageInfo> stageInfos{
        {.name = "lj",
         .access = rwAccess(Parallel::fields<Pos>(), Parallel::fields<Force>()),
         .supportedDevices = {0u, 1u}},
    };
    const std::map<std::type_index, uint64_t> fieldBytes{{typeid(Pos), 16384}, {typeid(Force), 16384}};

    Parallel::PlacementTable placement{deviceNames};
    Parallel::HeftPlanner planner;
    planner.warmupSteps = 1;
    planner.replanInterval = 3;
    planner.hysteresis = 0.15;

    const auto runStep = [&](double cpuUs, double gpuUs) {
        const auto curRules = placement.rules();
        const uint32_t dev = (Parallel::resolvePlacement(curRules, "lj", 0, "cpu0") == "gpu0") ? 1u : 0u;
        std::vector<Parallel::StageBuildSpec> specs{
            {.name = "lj", .access = stageInfos[0].access, .partDevices = {dev}},
        };
        const auto prog = Parallel::build(specs, 1, Parallel::BuildContext{.activeParts = {0u}});
        std::vector<double> timings(prog.instructions.size(), 5.0);
        for (size_t k = 0; k < prog.instructions.size(); ++k) {
            if (prog.instructions[k].kind == Parallel::InstructionKind::Run) timings[k] = (dev == 0u) ? cpuUs : gpuUs;
        }
        const std::vector<size_t> partRows{1000, 0};
        const Parallel::StepObservation obs{.partRows = partRows,
                                            .totalRows = 1000,
                                            .deviceNames = deviceNames,
                                            .stages = stageInfos,
                                            .fieldBufferBytes = &fieldBytes,
                                            .program = &prog,
                                            .instructionTimingsUs = timings,
                                            .gpuTimingsFresh = true};
        planner.observe(obs, placement);
    };

    // Warmup: cpu0 = 100 us, gpu0 = 90 us -> selects gpu0 (1 replan from initial cpu0).
    for (int i = 0; i < 6 && planner.phase() != "active"; ++i) runStep(100.0, 90.0);
    REQUIRE(planner.phase() == "active");
    REQUIRE(Parallel::resolvePlacement(placement.rules(), "lj", 0, "cpu0") == "gpu0");
    const int64_t initialReplans = planner.replans();

    // Small slowdown on gpu0 (96 us vs cpu0 = 100 us, well within 15% hysteresis): must NOT replan.
    for (int i = 0; i < 6; ++i) runStep(100.0, 96.0);
    REQUIRE(planner.replans() == initialReplans, "hysteresis ignores fluctuations below threshold");
    REQUIRE(Parallel::resolvePlacement(placement.rules(), "lj", 0, "cpu0") == "gpu0");

    // Severe slowdown on gpu0 (250 us vs cpu0 = 100 us): CostModel median updates -> replans back to cpu0!
    for (int i = 0; i < 40; ++i) runStep(100.0, 250.0);
    REQUIRE(planner.replans() > initialReplans, "HEFT replans when another device becomes >15% faster");
    REQUIRE(Parallel::resolvePlacement(placement.rules(), "lj", 0, "cpu0") == "cpu0");
}
