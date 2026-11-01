#include <lattice-test/Tests.hpp>
#include <parallel/Stage.hpp>

namespace {
struct X { static constexpr std::string_view name = "x"; };
struct V { static constexpr std::string_view name = "v"; };
struct F { static constexpr std::string_view name = "f"; };
struct E { static constexpr std::string_view name = "e"; };

Parallel::StageAccess access(std::vector<std::string_view> reads, std::vector<std::string_view> writes) {
    return {std::move(reads), std::move(writes)};
}
}

// Reading together is free; a write orders the stages that touch its column.
TEST(Parallel_stagesConflictOnlyThroughWrites, Lattice::Fixture) {
    const auto readsX = access(Parallel::columns<X>(), {});
    const auto writesX = access({}, Parallel::columns<X>());
    REQUIRE((!readsX.conflicts(readsX)), "two readers");
    REQUIRE((readsX.conflicts(writesX) && writesX.conflicts(readsX)), "a reader and a writer, either way");
    REQUIRE((writesX.conflicts(writesX)), "two writers of one column");
    REQUIRE((!writesX.conflicts(access(Parallel::columns<V>(), Parallel::columns<F>()))), "other columns");
}

// A Verlet step: the waves keep the order where it matters and put independent stages together.
TEST(Parallel_wavesOfAStep, Lattice::Fixture) {
    const std::vector stages{
        access(Parallel::columns<X, V, F>(), Parallel::columns<X, V>()), // predict
        access({}, Parallel::columns<F>()),                              // clear forces
        access({}, Parallel::columns<E>()),                              // clear energy: independent
        access(Parallel::columns<X>(), Parallel::columns<F>()),          // walls: after clear
        access(Parallel::columns<X>(), Parallel::columns<F, E>()),       // pairs: after walls, same columns
        access(Parallel::columns<F>(), Parallel::columns<V>()),          // correct
    };
    REQUIRE((Parallel::waves(stages) == std::vector<size_t>{0, 1, 0, 2, 3, 4}));
    REQUIRE((Parallel::waves({}).empty()));
}
