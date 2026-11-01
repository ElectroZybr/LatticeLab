#include <lattice-test/Tests.hpp>
#include <algorithmscpu/Algorithms.hpp>
#include <cmath>
#include <numeric>
#include <random>
#include <string>
#include <vector>

namespace {
std::vector<float> noise(size_t n) {
    std::mt19937 random(5);
    std::uniform_real_distribution<float> value(-1e3f, 1e3f);
    std::vector<float> values(n);
    for (auto& v : values) v = value(random) * std::pow(10.f, float(random() % 7));
    return values;
}

// grain 1: every team takes as many threads as it is given, also for small inputs.
Tasks::Team team(Tasks::Pool& pool, uint32_t workers) { return Tasks::Team{pool, workers, 1}; }

template<class Call>
bool rejects(Call&& call) {
    try {
        call();
    } catch (const Lattice::ExceptionBase&) { return true; }
    return false;
}

TEST(Algorithms_reduce_does_not_depend_on_threads, Lattice::Fixture) {
    Tasks::Pool pool{4};
    const auto values = noise(100'003);
    auto sum = [&](uint32_t workers) {
        return Algorithms::Cpu::reduce(team(pool, workers), std::span<const float>{values});
    };
    const float one = sum(1);
    REQUIRE(one == sum(2) && one == sum(3) && one == sum(4), "float sum is bitwise equal for any thread count");
    double exact = 0, magnitude = 0;
    for (float v : values) exact += v, magnitude += std::abs(v);
    REQUIRE(std::abs(one - exact) < 1e-5 * magnitude, "close to the exact sum");
    // Non-commutative but associative, across blocks: operand order is kept.
    std::vector<std::string> letters(3 * Algorithms::Blocks::size + 5);
    std::string expected;
    for (size_t i = 0; i < letters.size(); ++i) expected += letters[i] = std::string(1, char('a' + i % 26));
    REQUIRE(Algorithms::Cpu::reduce(team(pool, 4), std::span<const std::string>{letters}) == expected);
    REQUIRE(Algorithms::Cpu::reduce(team(pool, 4), std::span<const float>{}, 7.f) == 7.f, "empty is identity");
    std::vector<float> serial(values.size()), parallel(values.size());
    Algorithms::Cpu::exclusiveScan(team(pool, 1), std::span<const float>{values}, std::span<float>{serial});
    const float scanned =
        Algorithms::Cpu::exclusiveScan(team(pool, 4), std::span<const float>{values}, std::span<float>{parallel});
    REQUIRE(serial == parallel, "float scan is bitwise equal on one and on several threads");
    REQUIRE(scanned == one, "the scan total is the reduce of the same input");
}

TEST(Algorithms_scan_in_place_and_across_blocks, Lattice::Fixture) {
    Tasks::Pool pool{4};
    for (size_t n : {size_t(0), size_t(1), size_t(5), Algorithms::Blocks::size, 3 * Algorithms::Blocks::size + 1}) {
        std::vector<uint32_t> values(n);
        for (size_t i = 0; i < n; ++i) values[i] = uint32_t(i % 7 + 1);
        std::vector<uint32_t> expected(n);
        std::exclusive_scan(values.begin(), values.end(), expected.begin(), 0u);
        const auto total = std::accumulate(values.begin(), values.end(), 0u);
        auto inPlace = values;
        const auto got = Algorithms::Cpu::exclusiveScan(team(pool, 4), std::span<const uint32_t>{inPlace},
                                                        std::span<uint32_t>{inPlace});
        REQUIRE(inPlace == expected && got == total, "exclusive, in place, n = " + std::to_string(n));
        std::vector<uint32_t> inclusive(n), out(n);
        std::inclusive_scan(values.begin(), values.end(), inclusive.begin());
        Algorithms::Cpu::inclusiveScan(team(pool, 3), std::span<const uint32_t>{values}, std::span<uint32_t>{out});
        REQUIRE(out == inclusive, "inclusive, n = " + std::to_string(n));
    }
    std::vector<uint32_t> in(3), shorter(2);
    REQUIRE(rejects([&] {
                Algorithms::Cpu::exclusiveScan(team(pool, 1), std::span<const uint32_t>{in},
                                               std::span<uint32_t>{shorter});
            }),
            "scan into another size is rejected");
    REQUIRE(rejects([&] {
                Algorithms::Cpu::copy(team(pool, 1), std::span<const uint32_t>{in}, std::span<uint32_t>{shorter});
            }),
            "copy into another size is rejected");
}
}
