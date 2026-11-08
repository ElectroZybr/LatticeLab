#include <lattice-test/Tests.hpp>
// Runner object without plugin loading.
#include <iostream>
#include <stdexcept>
#include <string>
#include <checks/Runner.hpp>

namespace {
std::string text(const Lattice::ActionContext& context) {
    std::string result;
    for (const auto& item : context.output())
        if (const auto* value = std::get_if<Lattice::Value>(&item)) result += value->toString();
    return result;
}
}

TEST(Checks_contracts, Lattice::Fixture) {
    Runner bench;
    Lattice::ActionContext listed;
    bench.list(listed);
    REQUIRE((text(listed).find("Benchmarks") != std::string::npos), "list output");

    Lattice::ActionContext missing;
    bool failed = false;
    try {
        bench.view(missing, "nothing-1");
    } catch (const Lattice::ExceptionBase&) { failed = true; }
    REQUIRE((failed), "unknown result is rejected");
    REQUIRE((bench.resultCount() == 0), "no results yet");
    std::cout << "Checks: list and result lookup passed\n";
}
