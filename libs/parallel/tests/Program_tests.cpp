#include <lattice-test/Tests.hpp>
#include <parallel/Program.hpp>
#include <parallel/ProgramTables.hpp>
#include <parallelcpu/Executor.hpp>
#include <parallelwgpu/Program.hpp>
#include <transfercpu/Domain.hpp>
#include <algorithm>

namespace {

struct Pos {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "x"; };
    // clang-format on
    using Columns = std::tuple<X>;
};
struct Vel {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "vx"; };
    // clang-format on
    using Columns = std::tuple<X>;
};
using StartPos = Parallel::StepStart<Pos>;

Parallel::StageAccess stageAccess(std::vector<Parallel::Name> reads, std::vector<Parallel::Name> writes,
                                  Parallel::Reach reach = Parallel::Reach::Rows) {
    return {.reads = std::move(reads), .writes = std::move(writes), .reach = reach};
}

/// x += v
struct Drift final : Parallel::StageModelAPI, Parallel::Cpu::KernelAPI {
    Parallel::StageAccess access() const override {
        return stageAccess(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>());
    }
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override {
        const auto pos = io.read<Pos>();
        const auto next = io.write<Pos>();
        const auto vel = io.read<Vel>();
        for (size_t i = begin; i < end; ++i)
            next.column<Pos::X>()[i] = pos.column<Pos::X>()[i] + vel.column<Vel::X>()[i];
    }
};

/// v = x − x на начале шага + сумма x всех частей
struct Measure final : Parallel::StageModelAPI, Parallel::Cpu::KernelAPI {
    Parallel::StageAccess access() const override {
        return stageAccess(Parallel::fields<StartPos, Pos>(), Parallel::fields<Vel>(), Parallel::Reach::All);
    }
    void prepare() override { ++prepared; }
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override {
        float total = 0;
        for (size_t part = 0; part < 2; ++part)
            for (float x : io.read<Pos>(part).column<Pos::X>()) total += x;
        const auto start = io.read<StartPos>();
        const auto pos = io.read<Pos>();
        const auto vel = io.write<Vel>();
        for (size_t i = begin; i < end; ++i)
            vel.column<Vel::X>()[i] = pos.column<Pos::X>()[i] - start.column<Pos::X>()[i] + total;
    }
    int prepared = 0;
};

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

template<class Tag>
void fill(Data::Table& parts, size_t part, Transfer::DomainAPI& domain, std::vector<float> values) {
    auto write = parts.field<Tag>(part).write(domain);
    std::ranges::copy(values, Data::Cpu::write<Tag>(*write, values.size()).template column<typename Tag::X>().begin());
    parts.field<Tag>(part).publish(std::move(*write));
}

template<class Tag>
std::vector<float> latest(Data::Table& parts, size_t part) {
    const auto lease = parts.field<Tag>(part).source().latest()->read();
    const auto column = Data::Cpu::read<Tag>(lease, parts.rows(part)).template column<typename Tag::X>();
    return {column.begin(), column.end()};
}

}

// Instructions follow the stages over every part; an input names the instruction whose output
// it reads, the version the step began with, or every part for a stage that sees them all.
TEST(Parallel_program_links_inputs_to_their_producers, Lattice::Fixture) {
    const std::vector<std::optional<Parallel::StageAccess>> stages{
        stageAccess(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>()),                            // drift
        stageAccess(Parallel::fields<StartPos, Pos>(), Parallel::fields<Vel>(), Parallel::Reach::All), // measure
        stageAccess(Parallel::fields<Vel>(), Parallel::fields<Vel>()),                                 // damp
    };
    const auto program = Parallel::build(stages, 2);
    REQUIRE((program.instructions.size() == 6), "a stage over each of two parts");
    const auto& drift1 = program.instructions[1];
    REQUIRE((drift1.stage == 0 && drift1.part == 1 && drift1.after.empty() &&
             drift1.inputs[0].producer == Parallel::Input::StepStart),
            "the first stage reads the versions of the start");
    const auto& measure0 = program.instructions[2];
    REQUIRE((measure0.inputs.size() == 3), "its start position, then the positions of both parts");
    REQUIRE((measure0.inputs[0].name.stepStart && measure0.inputs[0].part == 0 &&
             measure0.inputs[0].producer == Parallel::Input::StepStart),
            "the start version even after the drift wrote the field");
    REQUIRE((measure0.inputs[1].part == 0 && measure0.inputs[1].producer == 0 && measure0.inputs[2].part == 1 &&
             measure0.inputs[2].producer == 1),
            "positions of every part after their drift");
    REQUIRE((measure0.after == std::vector<uint32_t>{0, 1}));
    const auto& damp1 = program.instructions[5];
    REQUIRE((damp1.inputs.size() == 1 && damp1.inputs[0].producer == 3 && damp1.after == std::vector<uint32_t>{3}),
            "a written field is read in its own part only");
}

// A stage without access — publication — waits for everything before it, everything after waits for it.
TEST(Parallel_program_opaque_stage_is_a_barrier, Lattice::Fixture) {
    const std::vector<std::optional<Parallel::StageAccess>> stages{
        stageAccess(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>()), // drift
        std::nullopt,                                                       // publish
        stageAccess(Parallel::fields<Vel>(), Parallel::fields<Vel>()),      // damp
        std::nullopt,                                                       // publish again
        std::nullopt,
    };
    const auto program = Parallel::build(stages, 2);
    REQUIRE((program.instructions.size() == 7), "two parts of drift, a barrier, two of damp, two barriers");
    const auto& barrier = program.instructions[2];
    REQUIRE((barrier.barrier && barrier.stage == 1 && barrier.inputs.empty() &&
             barrier.after == std::vector<uint32_t>{0, 1}),
            "the barrier waits for the drift of both parts");
    REQUIRE((program.instructions[3].after == std::vector<uint32_t>{2} &&
             program.instructions[4].after == std::vector<uint32_t>{2}),
            "the damp, independent of the drift, still waits for the barrier");
    REQUIRE((program.instructions[5].after == std::vector<uint32_t>{3, 4} &&
             program.instructions[6].after == std::vector<uint32_t>{5}),
            "barriers in a row wait for each other");
}

// The executor runs the program step after step over the latest versions; the result equals the
// stages applied by hand, and new stages give a new program on the next step.
TEST(Parallel_cpu_executor_steps_by_the_program, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Data::Table parts{{.parts = 2, .capacity = 4}};
    parts.add<Pos>({.buffers = 3});
    parts.add<Vel>();
    parts.setRows(0, 2);
    parts.setRows(1, 3);
    fill<Pos>(parts, 0, host, {1, 2});
    fill<Pos>(parts, 1, host, {3, 4, 5});
    fill<Vel>(parts, 0, host, {1, 1});
    fill<Vel>(parts, 1, host, {0, 2, 0});

    static Tasks::Pool pool{2};
    const Tasks::Team team{pool, 0, 1};
    Parallel::Cpu::Executor step{parts, host, team};
    Drift drift;
    Measure measure;
    struct Count final : Lattice::PipelineAPI {
        int runs = 0;
        void run() override { ++runs; }
    } publish;
    step.setStages({{&drift, &drift}, {.opaque = &publish}, {&measure, &measure}});
    step.run();
    REQUIRE((publish.runs == 1), "an opaque stage runs once a step");
    // x: {2, 3} {3, 6, 5}, sum 19; v = x − x₀ + 19
    REQUIRE(
        (latest<Pos>(parts, 0) == std::vector<float>{2, 3} && latest<Pos>(parts, 1) == std::vector<float>{3, 6, 5}));
    REQUIRE((latest<Vel>(parts, 0) == std::vector<float>{20, 20} &&
             latest<Vel>(parts, 1) == std::vector<float>{19, 21, 19}),
            "the step start and every part as the program says");
    REQUIRE((measure.prepared == 1), "a stage prepares once a step");
    step.run();
    REQUIRE((latest<Pos>(parts, 0) == std::vector<float>{22, 23}), "the next step reads the versions of this one");

    step.setStages({{&drift, &drift}});
    auto expected = latest<Pos>(parts, 1);
    const auto vel = latest<Vel>(parts, 1);
    for (size_t i = 0; i < expected.size(); ++i) expected[i] += vel[i];
    step.run();
    REQUIRE((step.program().instructions.size() == 2 && latest<Pos>(parts, 1) == expected), "new stages, new program");
    REQUIRE((publish.runs == 2), "the opaque stage left with the old stages");
    parts.close();
}

// Heterogeneous build automatically inserts deduplicated Copy instructions on domain transitions,
// respects StepStart initial domains, and brings Barrier reads back to the barrier domain.
TEST(Parallel_build_inserts_deduplicated_copies_and_respects_step_start_domains, Lattice::Fixture) {
    // 1. drift(Pos, Vel -> Pos) on cpu0, measure(Reach::All: StartPos, Pos -> Vel) with both parts on gpu0,
    //    damp(Vel -> Vel) on cpu0, publish(Barrier needing Pos on cpu0).
    const std::vector<Parallel::StageBuildSpec> specs{
        {.name = "drift",
         .access = stageAccess(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>()),
         .partDevices = {0, 0}},
        {.name = "measure",
         .access = stageAccess(Parallel::fields<StartPos, Pos>(), Parallel::fields<Vel>(), Parallel::Reach::All),
         .partDevices = {1, 1}},
        {.name = "damp",
         .access = stageAccess(Parallel::fields<Vel>(), Parallel::fields<Vel>()),
         .partDevices = {0, 0}},
        {.name = "publish", .access = std::nullopt, .barrierReads = Parallel::fields<Pos>(), .barrierDevice = 0},
    };
    const Parallel::DomainMap initialDomains{
        {{typeid(Pos), 0}, 0},
        {{typeid(Pos), 1}, 0},
        {{typeid(Vel), 0}, 1}, // GPU-resident from a previous step!
        {{typeid(Vel), 1}, 0},
    };
    const auto program = Parallel::build(specs, 2, initialDomains);

    const auto countCopies = [&](Parallel::Name field, uint32_t fromDev, uint32_t toDev) {
        size_t n = 0;
        for (const auto& inst : program.instructions) {
            if (inst.kind == Parallel::InstructionKind::Copy && inst.copyField &&
                inst.copyField->field == field.field && inst.fromDevice == fromDev && inst.device == toDev)
                ++n;
        }
        return n;
    };

    const Parallel::Name posName = Parallel::fields<Pos>().front();
    const Parallel::Name velName = Parallel::fields<Vel>().front();

    // drift needs Vel(p0) from initial gpu0 -> Copy(Vel, p0, gpu0->cpu0) == 1.
    REQUIRE((countCopies(velName, 1, 0) == 3),
            "Vel(p0) copied gpu0->cpu0 before drift, then Vel(p0,p1) copied gpu0->cpu0 before damp");
    // measure (Reach::All on both parts, both on gpu0) needs StartPos(p0,p1) AND Pos(p0,p1 from drift).
    // Deduplication ensures each (field, part, producer) is copied cpu0->gpu0 at most once!
    REQUIRE((countCopies(posName, 0, 1) == 4),
            "StartPos(p0,p1) and drift Pos(p0,p1) copied cpu0->gpu0 once per version");
    // publish reads Pos on cpu0 while Pos was last written by drift on cpu0: zero copies for Pos at barrier!
    bool anyPublishCopy = false;
    for (const auto& inst : program.instructions)
        if (inst.kind == Parallel::InstructionKind::Copy && inst.publishCopy) anyPublishCopy = true;
    REQUIRE((!anyPublishCopy), "Pos already lives on cpu0 when publish runs");

    // 2. When initial Pos is already on gpu0 and all Run stages are on gpu0, zero cpu0->gpu0 copies happen,
    //    and the publish barrier inserts one Copy(Pos, gpu0->cpu0, publishCopy=true) per part.
    const std::vector<Parallel::StageBuildSpec> allGpu{
        {.name = "drift",
         .access = stageAccess(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>()),
         .partDevices = {1, 1}},
        {.name = "publish", .access = std::nullopt, .barrierReads = Parallel::fields<Pos>(), .barrierDevice = 0},
    };
    const Parallel::DomainMap gpuStart{
        {{typeid(Pos), 0}, 1},
        {{typeid(Pos), 1}, 1},
        {{typeid(Vel), 0}, 1},
        {{typeid(Vel), 1}, 1},
    };
    const auto gpuProg = Parallel::build(allGpu, 2, gpuStart);
    REQUIRE((gpuProg.instructions.size() == 5), "2 Run + 2 barrier Copy(Pos) + 1 Barrier");
    REQUIRE((gpuProg.instructions[0].kind == Parallel::InstructionKind::Run && gpuProg.instructions[0].device == 1 &&
             gpuProg.instructions[1].kind == Parallel::InstructionKind::Run && gpuProg.instructions[1].device == 1 &&
             gpuProg.instructions[2].kind == Parallel::InstructionKind::Copy && gpuProg.instructions[2].publishCopy &&
             gpuProg.instructions[2].fromDevice == 1 && gpuProg.instructions[2].device == 0 &&
             gpuProg.instructions[3].kind == Parallel::InstructionKind::Copy && gpuProg.instructions[3].publishCopy &&
             gpuProg.instructions[4].kind == Parallel::InstructionKind::Barrier),
            "zero copies before GPU drift; two publish copies before barrier");
}

// PlacementTable parses ranges, enforces device/range validation, resolves last-matching rules,
// and ProgramTable exposes read-only binary windows of the active program.
TEST(Parallel_placement_and_program_tables, Lattice::Fixture) {
    REQUIRE((Parallel::parsePartRange("*")->all));
    REQUIRE((Parallel::parsePartRange("2")->begin == 2 && Parallel::parsePartRange("2")->end == 2));
    REQUIRE((Parallel::parsePartRange("0..3")->begin == 0 && Parallel::parsePartRange("0..3")->end == 3));
    REQUIRE((!Parallel::parsePartRange("") && !Parallel::parsePartRange("3..1") && !Parallel::parsePartRange("-1") &&
             !Parallel::parsePartRange("abc") && !Parallel::parsePartRange("0..")));

    Parallel::PlacementTable placement{{"cpu0", "gpu0"}};
    const uint64_t v0 = placement.version();
    REQUIRE((placement.rows() == 1 && placement.columns() == 3 && placement.cell(0, 0).get<std::string>() == "*" &&
             placement.cell(1, 0).get<std::string>() == "*" && placement.cell(2, 0).get<std::string>() == "cpu0"));

    placement.addRule({"lj", "0..1", "gpu0"});
    REQUIRE((placement.version() > v0));
    const auto rules = placement.rules();
    REQUIRE((Parallel::resolvePlacement(rules, "predict", 0) == "cpu0"));
    REQUIRE((Parallel::resolvePlacement(rules, "lj", 0) == "gpu0"));
    REQUIRE((Parallel::resolvePlacement(rules, "lj", 1) == "gpu0"));
    REQUIRE((Parallel::resolvePlacement(rules, "lj", 2) == "cpu0"));

    bool rejectedRange = false;
    try {
        placement.set(1, 1, Lattice::Value{std::string("3..1")});
    } catch (const std::exception&) { rejectedRange = true; }
    REQUIRE((rejectedRange), "PlacementTable rejects inverted range");

    bool rejectedDevice = false;
    try {
        placement.set(2, 1, Lattice::Value{std::string("tpu9")});
    } catch (const std::exception&) { rejectedDevice = true; }
    REQUIRE((rejectedDevice), "PlacementTable rejects unknown device");

    std::vector<std::byte> bin;
    uint64_t pStamp = 0;
    REQUIRE((placement.readBinaryWindow({.firstRow = 0, .rowCount = 10}, bin, pStamp) && !bin.empty() && pStamp != 0));
    REQUIRE((placement.readBinaryWindow({.firstRow = 0, .rowCount = 10}, bin, pStamp) && bin.empty()));

    const std::vector<Parallel::StageBuildSpec> specs{
        {.name = "predict",
         .access = stageAccess(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>()),
         .partDevices = {0}},
        {.name = "lj", .access = stageAccess(Parallel::fields<Pos>(), Parallel::fields<Vel>()), .partDevices = {1}},
        {.name = "publish", .access = std::nullopt, .barrierReads = {}, .barrierDevice = 0},
    };
    const auto prog = Parallel::build(specs, 1);
    Parallel::ProgramTable progTable;
    REQUIRE((progTable.columns() == 9 && !progTable.columnEditable(0)));
    bool roThrew = false;
    try {
        progTable.resize(1);
    } catch (const std::exception&) { roThrew = true; }
    REQUIRE((roThrew), "ProgramTable refuses resize");

    const std::vector<std::string> stageNames{"predict", "lj", "publish"};
    const std::vector<std::string> devNames{"cpu0", "gpu0"};
    const std::vector<double> timings(prog.instructions.size(), 12.5);
    progTable.update(prog, stageNames, devNames, timings);
    REQUIRE((progTable.rows() == prog.instructions.size()));
    REQUIRE((progTable.cell(1, 1).get<std::string>() == "copy" &&
             progTable.cell(4, 1).get<std::string>() == "cpu0 -> gpu0" && progTable.cell(8, 1).get<double>() == 12.5));

    uint64_t tStamp = 0;
    REQUIRE((progTable.readBinaryWindow({.firstRow = 0, .rowCount = 100}, bin, tStamp) && !bin.empty() && tStamp != 0));
    REQUIRE((progTable.readBinaryWindow({.firstRow = 0, .rowCount = 100}, bin, tStamp) && bin.empty()));

    // Contiguous ranges in `inputs` and `after` collapse to `A..B`; non-contiguous stay comma-separated.
    const std::vector<Parallel::StageBuildSpec> rangeSpecs{
        {.name = "predict",
         .access = stageAccess(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>()),
         .partDevices = {0, 0, 0, 0}},
        {.name = "lj",
         .access = stageAccess(Parallel::fields<Pos>(), Parallel::fields<Vel>(), Parallel::Reach::All),
         .partDevices = {0, 0, 0, 0}},
        {.name = "publish", .access = std::nullopt, .barrierReads = {}, .barrierDevice = 0},
    };
    const auto rangeProg = Parallel::build(rangeSpecs, 4);
    Parallel::ProgramTable rangeTable;
    const std::vector<std::string> rangeStages{"predict", "lj", "publish"};
    const std::vector<std::string> rangeDevs{"cpu0"};
    rangeTable.update(rangeProg, rangeStages, rangeDevs);
    REQUIRE((rangeTable.cell(5, 4).get<std::string>() == "Pos(p0..3@0..3)" &&
             rangeTable.cell(7, 4).get<std::string>() == "0..3"),
            "contiguous Reach::All inputs and dependencies collapse into ranges");
    REQUIRE((rangeTable.cell(7, 8).get<std::string>() == "0..7"), "barrier dependencies collapse into a single range");

    Parallel::Program gapProg;
    gapProg.parts = 4;
    gapProg.instructions.push_back({.stage = 0,
                                    .part = 0,
                                    .inputs = {{Parallel::fields<Pos>().front(), 0, 0},
                                               {Parallel::fields<Pos>().front(), 1, 1},
                                               {Parallel::fields<Pos>().front(), 3, 5}},
                                    .after = {0, 1, 2, 5, 7, 8}});
    const std::vector<std::string> gapStages{"gap"};
    rangeTable.update(gapProg, gapStages, rangeDevs);
    REQUIRE((rangeTable.cell(5, 0).get<std::string>() == "Pos(p0..1@0..1), Pos(p3@5)" &&
             rangeTable.cell(7, 0).get<std::string>() == "0..2, 5, 7..8"),
            "non-contiguous runs stay comma-separated");
}

TEST(Parallel_build_supports_resident_sets_active_parts_and_publish_kind, Lattice::Fixture) {
    const std::vector<Parallel::StageBuildSpec> specs{
        {.name = "drift",
         .access = stageAccess(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>()),
         .partDevices = {1, 0}},
        {.name = "measure",
         .access = stageAccess(Parallel::fields<Pos>(), Parallel::fields<Vel>(), Parallel::Reach::All),
         .partDevices = {1, 0}},
        {.name = "publish", .access = std::nullopt, .publishReads = Parallel::fields<Pos>()},
        {.name = "damp",
         .access = stageAccess(Parallel::fields<Vel>(), Parallel::fields<Vel>()),
         .partDevices = {1, 0}},
    };
    Parallel::BuildContext ctx;
    // Pos(p0) and Vel(p0) are already resident in both cpu0 and gpu0 (0, 1).
    ctx.resident[Parallel::FieldPartKey{typeid(Pos), 0}] = {0, 1};
    ctx.resident[Parallel::FieldPartKey{typeid(Vel), 0}] = {0, 1};
    ctx.activeParts = {0}; // part 1 inactive (empty): completely omitted from Run, Reach::All and Publish!

    const auto prog = Parallel::build(specs, 2, ctx);
    REQUIRE(prog.instructions.size() == 4, "zero copies + 2 runs (drift, measure) + 1 publish + 1 run (damp)");
    REQUIRE(prog.instructions[0].kind == Parallel::InstructionKind::Run);
    REQUIRE(prog.instructions[0].part == 0 && prog.instructions[0].device == 1);
    REQUIRE(prog.instructions[1].inputs.size() == 1 && prog.instructions[1].inputs[0].part == 0,
            "Reach::All skips inactive part 1");
    REQUIRE(prog.instructions[2].kind == Parallel::InstructionKind::Publish);
    REQUIRE(prog.instructions[2].device == 1 && prog.instructions[2].after == std::vector<uint32_t>{0},
            "Publish depends directly on drift (Pos producer) without a global barrier");
    REQUIRE(prog.instructions[3].kind == Parallel::InstructionKind::Run &&
                prog.instructions[3].after == std::vector<uint32_t>{1},
            "Publish does not act as a fence blocking damp");

    // Multi-device Publish gets AnyDevice when published parts reside on different devices.
    Parallel::BuildContext twoPartCtx;
    twoPartCtx.resident[Parallel::FieldPartKey{typeid(Pos), 0}] = {0, 1};
    twoPartCtx.resident[Parallel::FieldPartKey{typeid(Pos), 1}] = {0};
    twoPartCtx.resident[Parallel::FieldPartKey{typeid(Vel), 0}] = {0, 1};
    twoPartCtx.resident[Parallel::FieldPartKey{typeid(Vel), 1}] = {0};
    twoPartCtx.activeParts = {0, 1};
    const auto splitProg = Parallel::build(specs, 2, twoPartCtx);
    const auto pubIt =
        std::ranges::find(splitProg.instructions, Parallel::InstructionKind::Publish, &Parallel::Instruction::kind);
    REQUIRE(pubIt != splitProg.instructions.end() && pubIt->device == Parallel::Instruction::AnyDevice,
            "Publish spanning gpu0 and cpu0 uses AnyDevice");

    const std::vector<std::string> stageNames{"drift", "measure", "publish", "damp"};
    const std::vector<std::string> devNames{"cpu0", "gpu0"};
    Parallel::ProgramTable table;
    table.update(splitProg, stageNames, devNames);
    const auto rowIdx = static_cast<size_t>(std::distance(splitProg.instructions.begin(), pubIt));
    REQUIRE(table.cell(1, rowIdx).get<std::string>() == "publish");
    REQUIRE(table.cell(4, rowIdx).get<std::string>() == "any");
}
