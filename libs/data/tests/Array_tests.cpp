#include <lattice-test/Tests.hpp>
#include <data/Array.hpp>
#include <data-cpu/Array.hpp>
#include <data-cpu/Cpu.hpp>
#include <transfer-cpu/Domain.hpp>

#include <array>
#include <limits>
#include <optional>
#include <type_traits>

namespace {

struct Coordinate {
    float x, y, z;
    friend bool operator==(const Coordinate&, const Coordinate&) = default;
};

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

template<class F>
void rejects(F&& action) {
    bool failed = false;
    try {
        action();
    } catch (const Lattice::ExceptionBase&) { failed = true; }
    REQUIRE(failed, "invalid array access is refused");
}

using View = Data::Cpu::Array<Coordinate>;
using ConstView = Data::Cpu::Array<const Coordinate>;
using Array = Data::Array<Coordinate>;
static_assert(sizeof(View) == sizeof(std::span<Coordinate>));
static_assert(std::is_trivially_copyable_v<View>);
static_assert(View::schema() == ConstView::schema());
static_assert(View::schema() != Data::Cpu::Array<std::array<float, 3>>::schema());

TEST(Data_arrayLocalAccessIsBorrowed, Lattice::Fixture) {
    std::array<Coordinate, 2> owner{{{1, 2, 3}, {4, 5, 6}}};
    View local{std::span<Coordinate>{owner}};
    REQUIRE(local.values().data() == owner.data(), "typed access uses the owner's memory");
    REQUIRE(local.size() == 2 && local.size_bytes() == sizeof(owner) && local.stride() == sizeof(Coordinate));
    local.values()[1].z = 9;
    REQUIRE(owner[1].z == 9, "writes go directly to the owner");

    const auto bytes = std::as_bytes(std::span{owner});
    const auto checked = ConstView::fromBytes(bytes, View::schema());
    REQUIRE(checked.values().data() == owner.data() && checked.values()[1].z == 9,
            "checked access neither copies nor replaces storage");
    static_assert(std::is_same_v<decltype(checked.values()), std::span<const Coordinate>>);
}

TEST(Data_arrayChecksSchemaExtentAndAlignment, Lattice::Fixture) {
    std::array<Coordinate, 2> owner{};
    auto bytes = std::as_writable_bytes(std::span{owner});
    rejects([&] { View::fromBytes(bytes, Data::Cpu::Array<float>::schema()); });
    rejects([&] { View::fromBytes(bytes.first(bytes.size() - 1), View::schema()); });
    alignas(Coordinate) std::array<std::byte, sizeof(Coordinate) + 1> unaligned{};
    rejects([&] { View::fromBytes(std::span{unaligned}.subspan(1), View::schema()); });
    rejects([] { View::bytes(std::numeric_limits<size_t>::max() / sizeof(Coordinate) + 1); });
    REQUIRE(View::fromBytes({}, View::schema()).values().empty(), "empty arrays are valid");
}

TEST(Data_arrayOldReadSurvivesPublicationAndOwner, Lattice::Fixture) {
    std::optional<Transfer::ReadLease> old;
    {
        Inline executor;
        Transfer::Cpu::Domain host{{1}, executor};
        Array array{{51, 1}, 2};
        REQUIRE(array.size() == 2 && array.layout() == Array::layout(2));
        REQUIRE(!array.read(), "there is no version before the first publication");
        auto first = array.write(host);
        REQUIRE(first.has_value());
        auto initial = Data::Cpu::write<Coordinate>(*first).values();
        initial[0] = {1, 2, 3};
        initial[1] = {4, 5, 6};
        const auto snapshot = array.publish(std::move(*first));
        old = array.read();
        REQUIRE(old.has_value() && old->stamp() == snapshot.stamp());
        rejects([&] { (void)Data::Cpu::write<Coordinate>(*first); });
        const auto before = Data::Cpu::read<Coordinate>(*old).values();

        auto second = array.write(host);
        REQUIRE(second.has_value());
        auto updated = Data::Cpu::write<Coordinate>(*second).values();
        REQUIRE(updated.data() != before.data(), "a pinned publication cannot be overwritten");
        updated[0] = {7, 8, 9};
        updated[1] = {10, 11, 12};
        REQUIRE((before[0] == Coordinate{1, 2, 3} && array.read()->stamp() == snapshot.stamp()),
                "preparing a new version does not change the published one");
        const auto latest = array.publish(std::move(*second));
        auto read = array.read();
        REQUIRE(read.has_value() && read->stamp() == latest.stamp());
        const auto current = Data::Cpu::read<Coordinate>(*read).values();
        REQUIRE((current[0] == Coordinate{7, 8, 9} && before[0] == Coordinate{1, 2, 3}),
                "old and new readers see their own versions");
        REQUIRE(old->stamp() != read->stamp() && array.poolStats(host).allocations == 2);
        array.close();
        REQUIRE(array.idle());
    }
    REQUIRE((Data::Cpu::read<Coordinate>(*old).values()[1] == Coordinate{4, 5, 6}),
            "the existing lease retains storage after source and domain destruction");
}

TEST(Data_arrayUsesExistingReadinessAndConsumerPin, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array array{{51, 2}, 1, {.buffers = 1}};
    auto write = array.write(host);
    Data::Cpu::write<Coordinate>(*write).values()[0] = {2, 3, 4};
    ::Async::CompletionSource produced, consumed;
    auto read = [&] {
        auto snapshot = array.publish(std::move(*write), produced.completion());
        rejects([&] { (void)snapshot.read(); });
        REQUIRE(!array.read(), "a pending producer does not block the reader");
        produced.succeed();
        return snapshot.read();
    }();
    const auto value = Data::Cpu::read<Coordinate>(read).values();
    REQUIRE((value[0] == Coordinate{2, 3, 4}));
    static_assert(std::is_same_v<decltype(value), const std::span<const Coordinate>>);
    read.releaseAfter(consumed.completion());
    rejects([&] { (void)Data::Cpu::read<Coordinate>(read); });
    // write withdraws the cached latest; the consumer is now the only pin.
    REQUIRE(!array.write(host), "a one-buffer pool cannot reuse the consumer's allocation");
    auto available = array.whenWritable(host);
    REQUIRE(available.status() == ::Async::Completion::Status::Pending);
    REQUIRE(value[0].z == 4, "the consumer's pin keeps the borrowed memory alive");
    consumed.succeed();
    REQUIRE(available.status() == ::Async::Completion::Status::Ready);
    auto next = array.write(host);
    REQUIRE(next.has_value() && array.poolStats(host).allocations == 1, "completed consumption permits reuse");
    array.close();
}

TEST(Data_arrayMovedAndAbandonedHandles, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array array{{51, 3}, 1};
    auto first = array.write(host);
    Data::Cpu::write<Coordinate>(*first).values()[0] = {1, 2, 3};
    array.publish(std::move(*first));
    auto firstRead = array.read();
    auto movedRead = std::move(*firstRead);
    rejects([&] { (void)Data::Cpu::read<Coordinate>(*firstRead); });
    REQUIRE((Data::Cpu::read<Coordinate>(movedRead).values()[0] == Coordinate{1, 2, 3}));

    auto next = array.write(host);
    Data::Cpu::write<Coordinate>(*next).values()[0] = {7, 8, 9};
    auto movedWrite = std::move(*next);
    rejects([&] { (void)Data::Cpu::write<Coordinate>(*next); });
    next.reset();
    REQUIRE((Data::Cpu::write<Coordinate>(movedWrite).values()[0] == Coordinate{7, 8, 9}));
    array.close();
    rejects([&] { array.publish(std::move(movedWrite)); });
    REQUIRE(!array.write(host) && !array.read());
    REQUIRE((Data::Cpu::read<Coordinate>(movedRead).values()[0] == Coordinate{1, 2, 3}),
            "closing the owner keeps existing readers valid");
}

TEST(Data_arrayAbortAndRelayout, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array array{{51, 4}, 2, {.buffers = 1}};
    {
        auto write = array.write(host);
        Data::Cpu::write<Coordinate>(*write).values()[0] = {9, 8, 7};
    }
    REQUIRE(!array.read(), "abandoning a write does not publish a version");
    auto first = array.write(host);
    REQUIRE(first.has_value() && array.poolStats(host).allocations == 1);
    Data::Cpu::write<Coordinate>(*first).values()[0] = {1, 2, 3};
    const auto oldSnap = array.publish(std::move(*first));
    const auto oldRead = oldSnap.read();

    array.relayout(4);
    REQUIRE(array.size() == 4 && array.layout() == Array::layout(4));
    auto grown = array.write(host);
    REQUIRE(grown.has_value());
    auto values = Data::Cpu::write<Coordinate>(*grown).values();
    REQUIRE(values.size() == 4);
    values[3] = {4, 5, 6};
    const auto newSnap = array.publish(std::move(*grown));
    REQUIRE(newSnap.stamp().version.epoch != oldSnap.stamp().version.epoch);
    REQUIRE(Data::Cpu::read<Coordinate>(oldRead).values().size() == 2);
    REQUIRE((Data::Cpu::read<Coordinate>(*array.read()).values()[3] == Coordinate{4, 5, 6}));
    array.close();
}

TEST(Data_arrayChecksReceivedLeaseAndProducerFailure, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array array{{51, 5}, 1};
    auto write = array.write(host);
    Data::Cpu::write<Coordinate>(*write).values()[0] = {1, 2, 3};
    const auto snapshot = array.publish(std::move(*write));
    rejects([&] { (void)Data::Cpu::read<float>(snapshot.read()); });

    auto failed = array.write(host);
    Data::Cpu::write<Coordinate>(*failed).values()[0] = {4, 5, 6};
    ::Async::CompletionSource produced;
    array.publish(std::move(*failed), produced.completion());
    produced.fail(std::make_exception_ptr(Lattice::Exception<Array>("producer failed")));
    rejects([&] { (void)array.read(); });
    const auto previous = snapshot.read();
    REQUIRE((Data::Cpu::read<Coordinate>(previous).values()[0] == Coordinate{1, 2, 3}),
            "a failed producer does not invalidate an old snapshot");
    array.close();
}

TEST(Data_arrayEmptyResource, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Array array{{51, 6}, 0};
    auto write = array.write(host);
    REQUIRE(write.has_value() && Data::Cpu::write<Coordinate>(*write).values().empty());
    array.publish(std::move(*write));
    auto read = array.read();
    REQUIRE(read.has_value() && Data::Cpu::read<Coordinate>(*read).values().empty());
    array.close();
}

} // namespace
