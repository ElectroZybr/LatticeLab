#include <lattice-test/Tests.hpp>
#include <parallel/Program.hpp>
#include <parallelcpu/Executor.hpp>
#include <transfercpu/Domain.hpp>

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

Parallel::StageAccess access(std::vector<Parallel::Name> reads, std::vector<Parallel::Name> writes,
                             Parallel::Reach reach = Parallel::Reach::Rows) {
    return {.reads = std::move(reads), .writes = std::move(writes), .reach = reach};
}

/// x += v
struct Drift final : Parallel::StageModelAPI, Parallel::Cpu::KernelAPI {
    Parallel::StageAccess access() const override {
        return ::access(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>());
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
        return ::access(Parallel::fields<StartPos, Pos>(), Parallel::fields<Vel>(), Parallel::Reach::All);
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
        access(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>()),                            // drift
        access(Parallel::fields<StartPos, Pos>(), Parallel::fields<Vel>(), Parallel::Reach::All), // measure
        access(Parallel::fields<Vel>(), Parallel::fields<Vel>()),                                 // damp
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
        access(Parallel::fields<Pos, Vel>(), Parallel::fields<Pos>()), // drift
        std::nullopt,                                                  // publish
        access(Parallel::fields<Vel>(), Parallel::fields<Vel>()),      // damp
        std::nullopt,                                                  // publish again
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
