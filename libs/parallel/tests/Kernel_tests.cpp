#include <lattice-test/Tests.hpp>
#include <parallel/Stage.hpp>
#include <parallelcpu/Kernel.hpp>
#include <transfer-cpu/Domain.hpp>

namespace {

struct Pos {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "x"; };
    struct Y { using type = float; static constexpr std::string_view name = "y"; };
    // clang-format on
    using Columns = std::tuple<X, Y>;
};
struct Vel {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "vx"; };
    struct Y { using type = float; static constexpr std::string_view name = "vy"; };
    // clang-format on
    using Columns = std::tuple<X, Y>;
};

/// Модель: что стадия читает и пишет.
struct Drift final : Parallel::StageModelAPI {
    float dt = 0.5f;
    Parallel::StageAccess access() const override {
        return {.reads = Parallel::fields<Pos, Vel>(), .writes = Parallel::fields<Pos>()};
    }
};

/// Ядро на CPU: новая версия позиций из старой и скоростей.
struct CpuDrift final : Parallel::Cpu::KernelAPI {
    explicit CpuDrift(const Drift& model) : model(model) {}
    void run(const Parallel::Cpu::PartIo& io, size_t begin, size_t end) override {
        const auto pos = io.read<Pos>();
        const auto vel = io.read<Vel>();
        const auto next = io.write<Pos>();
        for (size_t i = begin; i < end; ++i) {
            next.column<Pos::X>()[i] = pos.column<Pos::X>()[i] + model.dt * vel.column<Vel::X>()[i];
            next.column<Pos::Y>()[i] = pos.column<Pos::Y>()[i] + model.dt * vel.column<Vel::Y>()[i];
        }
    }
    const Drift& model;
};

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

template<class Tag>
Transfer::Snapshot fill(Data::Table& parts, size_t part, Transfer::DomainAPI& domain, float value) {
    auto write = parts.field<Tag>(part).write(domain);
    const auto view = Data::Cpu::write<Tag>(*write, parts.rows(part));
    [&]<class... C>(std::tuple<C...>*) {
        (std::ranges::fill(view.template column<C>(), value), ...);
    }(static_cast<typename Tag::Columns*>(nullptr));
    return parts.field<Tag>(part).publish(std::move(*write));
}

}

// An executor feeds a kernel the versions it reads and a buffer for the one it writes; rows
// of a part may go to the kernel in pieces, the read versions never change.
TEST(Parallel_cpu_kernel_over_a_part, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Data::Table atoms{{.parts = 2, .capacity = 16}};
    atoms.add<Pos>();
    atoms.add<Vel>();
    atoms.setRows(0, 3);
    atoms.setRows(1, 4);
    const auto other = fill<Pos>(atoms, 0, host, 7.0f);
    const auto pos = fill<Pos>(atoms, 1, host, 1.0f);
    const auto vel = fill<Vel>(atoms, 1, host, 2.0f);
    const auto posLease = atoms.field<Pos>(1).read(pos, host).read();
    const auto velLease = atoms.field<Vel>(1).read(vel, host).read();
    const auto otherLease = atoms.field<Pos>(0).read(other, host).read();
    auto next = atoms.field<Pos>(1).write(host);

    Drift drift;
    CpuDrift kernel{drift};
    Parallel::Cpu::PartIo io{1, atoms.rows(1)};
    io.input<Pos>(1, posLease, atoms.rows(1));
    io.input<Vel>(1, velLease, atoms.rows(1));
    io.input<Pos>(0, otherLease, atoms.rows(0));
    io.output<Pos>(*next);
    kernel.run(io, 0, 2);
    kernel.run(io, 2, 4);
    const auto moved = atoms.field<Pos>(1).publish(std::move(*next));

    const auto result = Data::Cpu::read<Pos>(atoms.field<Pos>(1).read(moved, host).read(), atoms.rows(1));
    REQUIRE((std::ranges::all_of(result.column<Pos::X>(), [](float x) { return x == 2.0f; }) &&
             std::ranges::all_of(result.column<Pos::Y>(), [](float y) { return y == 2.0f; })),
            "x + dt·v over both pieces of rows");
    REQUIRE((Data::Cpu::read<Pos>(posLease, 4).column<Pos::X>()[0] == 1.0f), "the read version did not change");
    REQUIRE((io.read<Pos>(0).column<Pos::Y>()[2] == 7.0f && io.read<Pos>(0).rows() == 3),
            "a part sees another part it was given");
    bool missing = false;
    try {
        io.read<Vel>(0);
    } catch (const Lattice::ExceptionBase&) { missing = true; }
    REQUIRE((missing), "an input the executor did not give is an error");

    Parallel::StageAccess pushVelocities{.writes = Parallel::fields<Vel>()};
    REQUIRE((drift.access().conflicts(pushVelocities) && drift.access().reach == Parallel::Reach::Rows));
    atoms.close();
    REQUIRE((atoms.idle()));
}
