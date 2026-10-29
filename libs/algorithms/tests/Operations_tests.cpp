#include <lattice-test/Tests.hpp>
#include <algorithmscpu/Operations.hpp>
#include <data/Array.hpp>

namespace {
using Status = Parallel::Cpu::Status;

TEST(Algorithms_operations_chain_through_versions, Lattice::Fixture) {
    Tasks::Pool pool{4};
    Transfer::Cpu::Provider host{{1}};
    Data::Array<uint32_t> lengths{{81, 1}, host, 5}, offsets{{81, 2}, host, 5}, total{{81, 3}, host, 1};
    Transfer::CompletionSource produced;
    auto write = lengths.tryWrite();
    std::ranges::copy(std::array<uint32_t, 5>{3, 0, 2, 4, 1}, write->values().begin());
    const auto input = write->publish(Transfer::Changes::full(), produced.completion());

    const auto prefix = Algorithms::scan<uint32_t>(input, offsets.source().dataset());
    REQUIRE(Algorithms::Cpu::tryExecute(pool, 4, offsets.source(), prefix).status == Status::WaitingInputs,
            "a pending input producer: nothing runs, no output buffer taken");
    produced.succeed();
    auto scanned = Algorithms::Cpu::tryExecute(pool, 4, offsets.source(), prefix);
    REQUIRE(scanned.status == Status::Published);
    REQUIRE((std::ranges::equal(offsets.tryRead()->values(), std::array<uint32_t, 5>{0, 3, 3, 5, 9})));

    // The published scan version is the exact input of the next operation.
    const auto sum = Algorithms::reduce<uint32_t>(*scanned.snapshot, total.source().dataset());
    REQUIRE(Algorithms::Cpu::tryExecute(pool, 2, total.source(), sum).status == Status::Published);
    REQUIRE(total.tryRead()->values()[0] == 20);

    bool rejected = false;
    try {
        Algorithms::Cpu::tryExecute(pool, 1, offsets.source(),
                                    Algorithms::reduce<uint32_t>(input, offsets.source().dataset()));
    } catch (const Lattice::ExceptionBase&) { rejected = true; }
    REQUIRE(rejected, "a reduction into an array of five elements is rejected");
    rejected = false;
    try {
        Algorithms::scan<float>(input, offsets.source().dataset());
    } catch (const Lattice::ExceptionBase&) { rejected = true; }
    REQUIRE(rejected, "an input of another element type is rejected");
}
}
