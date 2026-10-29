#include <lattice-test/Tests.hpp>
#include <algorithmscpu/Algorithms.hpp>
#include <cmath>
#include <numeric>
#include <random>
#include <string>
#include <vector>

namespace {
using Algorithms::Cpu::Blocks;

std::vector<float> noise(size_t n) {
    std::mt19937 random(5);
    std::uniform_real_distribution<float> value(-1e3f, 1e3f);
    std::vector<float> values(n);
    for (auto& v : values) v = value(random) * std::pow(10.f, float(random() % 7));
    return values;
}

TEST(Algorithms_reduce_does_not_depend_on_workers, Lattice::Fixture) {
    Tasks::Pool pool{4};
    const auto values = noise(100'003);
    auto sum = [&](size_t workers) {
        return Algorithms::Cpu::reduce(pool, workers, std::span<const float>{values}, 0.f, std::plus<>{}, Blocks{1000});
    };
    const float one = sum(1);
    REQUIRE(one == sum(2) && one == sum(3) && one == sum(4), "float sum is bitwise equal for any worker count");
    double exact = 0, magnitude = 0;
    for (float v : values) exact += v, magnitude += std::abs(v);
    REQUIRE(std::abs(one - exact) < 1e-5 * magnitude, "close to the exact sum");
    // Non-commutative but associative: operand order is kept.
    std::vector<std::string> letters;
    for (char c = 'a'; c <= 'z'; ++c) letters.emplace_back(1, c);
    const auto text = Algorithms::Cpu::reduce(pool, 4, std::span<const std::string>{letters}, std::string{},
                                              std::plus<>{}, Blocks{3});
    REQUIRE(text == "abcdefghijklmnopqrstuvwxyz");
    REQUIRE(Algorithms::Cpu::reduce(pool, 4, std::span<const float>{}, 7.f, std::plus<>{}) == 7.f, "empty is identity");
    std::vector<float> serial(values.size()), parallel(values.size());
    Algorithms::Cpu::exclusiveScan(pool, 1, std::span<const float>{values}, std::span<float>{serial}, 0.f,
                                   std::plus<>{}, Blocks{1000});
    Algorithms::Cpu::exclusiveScan(pool, 4, std::span<const float>{values}, std::span<float>{parallel}, 0.f,
                                   std::plus<>{}, Blocks{1000});
    REQUIRE(serial == parallel, "float scan is bitwise equal on one and on several workers");
    const float scanned = Algorithms::Cpu::exclusiveScan(pool, 4, std::span<const float>{values},
                                                         std::span<float>{parallel}, 0.f, std::plus<>{}, Blocks{1000});
    REQUIRE(scanned == one, "the scan total is the reduce of the same input");
    const std::vector<float> few(values.begin(), values.begin() + 100);
    std::vector<float> inPlace = few;
    REQUIRE(Algorithms::Cpu::exclusiveScan(pool, 4, std::span<const float>{inPlace}, std::span<float>{inPlace}, 0.f,
                                           std::plus<>{}) ==
                Algorithms::Cpu::reduce(pool, 4, std::span<const float>{few}, 0.f, std::plus<>{}),
            "also in one block, in place");
}

TEST(Algorithms_scan_in_place_and_across_blocks, Lattice::Fixture) {
    Tasks::Pool pool{4};
    for (size_t n : {0u, 1u, 5u, 64u, 1001u}) {
        std::vector<uint32_t> values(n);
        for (size_t i = 0; i < n; ++i) values[i] = uint32_t(i % 7 + 1);
        std::vector<uint32_t> expected(n);
        std::exclusive_scan(values.begin(), values.end(), expected.begin(), 0u);
        const auto total = std::accumulate(values.begin(), values.end(), 0u);
        auto inPlace = values;
        const auto got = Algorithms::Cpu::exclusiveScan(pool, 4, std::span<const uint32_t>{inPlace},
                                                        std::span<uint32_t>{inPlace}, 0u, std::plus<>{}, Blocks{16});
        REQUIRE(inPlace == expected && got == total, "exclusive, in place, n = " + std::to_string(n));
        std::vector<uint32_t> inclusive(n);
        std::inclusive_scan(values.begin(), values.end(), inclusive.begin());
        std::vector<uint32_t> out(n);
        Algorithms::Cpu::inclusiveScan(pool, 3, std::span<const uint32_t>{values}, std::span<uint32_t>{out}, 0u,
                                       std::plus<>{}, Blocks{16});
        REQUIRE(out == inclusive, "inclusive, n = " + std::to_string(n));
        std::vector<uint32_t> serial(n);
        Algorithms::Cpu::inclusiveScan(pool, 1, std::span<const uint32_t>{values}, std::span<uint32_t>{serial}, 0u,
                                       std::plus<>{}, Blocks{16});
        REQUIRE(serial == inclusive, "one worker, n = " + std::to_string(n));
    }
    std::vector<uint32_t> in(3), shorter(2);
    bool rejected = false;
    try {
        Algorithms::Cpu::exclusiveScan(pool, 1, std::span<const uint32_t>{in}, std::span<uint32_t>{shorter}, 0u,
                                       std::plus<>{});
    } catch (const Lattice::ExceptionBase&) { rejected = true; }
    REQUIRE(rejected, "output of another size is rejected");
}
}
