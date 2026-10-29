#include <lattice-test/Tests.hpp>
#include <data/ArrayView.hpp>
#include <data/Array.hpp>

#include <array>
#include <limits>
#include <optional>
#include <type_traits>

namespace {

struct Coordinate {
    float x, y, z;
    friend bool operator==(const Coordinate&, const Coordinate&) = default;
};

template<class F>
void rejects(F&& action) {
    bool failed = false;
    try {
        action();
    } catch (const Lattice::ExceptionBase&) { failed = true; }
    REQUIRE(failed, "invalid array access is refused");
}

using View = Data::ArrayView<Coordinate>;
using ConstView = Data::ArrayView<const Coordinate>;
using Array = Data::Array<Coordinate>;
static_assert(sizeof(View) == sizeof(std::span<Coordinate>));
static_assert(std::is_trivially_copyable_v<View>);
static_assert(View::schema() == ConstView::schema());
static_assert(View::schema() != Data::ArrayView<std::array<float, 3>>::schema());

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
    rejects([&] { View::fromBytes(bytes, Data::ArrayView<float>::schema()); });
    rejects([&] { View::fromBytes(bytes.first(bytes.size() - 1), View::schema()); });
    alignas(Coordinate) std::array<std::byte, sizeof(Coordinate) + 1> unaligned{};
    rejects([&] { View::fromBytes(std::span{unaligned}.subspan(1), View::schema()); });
    rejects([] { View::bytes(std::numeric_limits<size_t>::max() / sizeof(Coordinate) + 1); });
    REQUIRE(View::fromBytes({}, View::schema()).values().empty(), "empty arrays are valid");
}

TEST(Data_arrayOldReadSurvivesPublicationAndOwner, Lattice::Fixture) {
    std::optional<Array::Read> old;
    {
        ::Transfer::Cpu::Provider host{{1}};
        Array array{{51, 1}, host, 2};
        REQUIRE(array.size() == 2 && array.layout() == Array::layout(2));
        REQUIRE(!array.tryRead(), "there is no version before the first publication");
        auto first = array.tryWrite();
        REQUIRE(first.has_value());
        auto initial = first->values();
        initial[0] = {1, 2, 3};
        initial[1] = {4, 5, 6};
        const auto snapshot = first->publish();
        old = array.tryRead();
        REQUIRE(old.has_value() && old->stamp() == snapshot.stamp());
        rejects([&] { (void)first->values(); });
        const auto before = old->values();

        auto second = array.tryWrite();
        REQUIRE(second.has_value());
        auto updated = second->values();
        REQUIRE(updated.data() != before.data(), "a pinned publication cannot be overwritten");
        updated[0] = {7, 8, 9};
        updated[1] = {10, 11, 12};
        REQUIRE((before[0] == Coordinate{1, 2, 3} && array.tryRead()->stamp() == snapshot.stamp()),
                "preparing a new version does not change the published one");
        const auto latest = second->publish();
        auto read = array.tryRead();
        REQUIRE(read.has_value() && read->stamp() == latest.stamp());
        const auto current = read->values();
        REQUIRE((current[0] == Coordinate{7, 8, 9} && before[0] == Coordinate{1, 2, 3}),
                "old and new readers see their own versions");
        REQUIRE(old->stamp() != read->stamp() && array.source().poolStats().allocations == 2);
    }
    REQUIRE((old->values()[1] == Coordinate{4, 5, 6}),
            "the existing lease retains storage after source and provider destruction");
}

TEST(Data_arrayUsesExistingReadinessAndConsumerPin, Lattice::Fixture) {
    ::Transfer::Cpu::Provider host{{1}};
    Array array{{51, 2}, host, 1, {.buffers = 1}};
    auto write = array.tryWrite();
    write->values()[0] = {2, 3, 4};
    ::Transfer::CompletionSource produced, consumed;
    auto read = [&] {
        auto snapshot = write->publish({}, produced.completion());
        rejects([&] { (void)snapshot.read(); });
        REQUIRE(!array.tryRead(), "a pending producer does not block the reader");
        produced.succeed();
        return Array::Read{snapshot.read()};
    }();
    const auto value = read.values();
    REQUIRE((value[0] == Coordinate{2, 3, 4}));
    static_assert(std::is_same_v<decltype(read.values()), std::span<const Coordinate>>);
    read.releaseAfter(consumed.completion());
    rejects([&] { (void)read.values(); });
    // tryWrite withdraws the cached latest; the consumer is now the only pin.
    REQUIRE(!array.tryWrite(), "a one-buffer pool cannot reuse the consumer's allocation");
    auto available = array.whenWritable();
    REQUIRE(available.status() == ::Transfer::Completion::Status::Pending);
    REQUIRE(value[0].z == 4, "the consumer's pin keeps the borrowed memory alive");
    consumed.succeed();
    REQUIRE(available.status() == ::Transfer::Completion::Status::Ready);
    auto next = array.tryWrite();
    REQUIRE(next.has_value() && array.source().poolStats().allocations == 1, "completed consumption permits reuse");
}

TEST(Data_arrayMovedAndAbandonedHandles, Lattice::Fixture) {
    ::Transfer::Cpu::Provider host{{1}};
    Array array{{51, 3}, host, 1};
    auto first = array.tryWrite();
    first->values()[0] = {1, 2, 3};
    const auto snapshot = first->publish();
    auto firstRead = array.tryRead();
    auto movedRead = std::move(*firstRead);
    rejects([&] { (void)firstRead->values(); });
    REQUIRE((movedRead.values()[0] == Coordinate{1, 2, 3}));

    auto next = array.tryWrite();
    next->values()[0] = {7, 8, 9};
    auto movedWrite = std::move(*next);
    rejects([&] { (void)next->values(); });
    next.reset();
    REQUIRE((movedWrite.values()[0] == Coordinate{7, 8, 9}));
    array.close();
    rejects([&] { movedWrite.publish(); });
    rejects([&] { (void)movedWrite.values(); });
    REQUIRE(!array.tryWrite() && !array.tryRead());
    REQUIRE((movedRead.values()[0] == Coordinate{1, 2, 3}), "closing the owner keeps existing readers valid");
}

TEST(Data_arrayAbortAndWriterOutlivesOwner, Lattice::Fixture) {
    ::Transfer::Cpu::Provider host{{1}};
    std::optional<Array::Write> abandoned;
    {
        Array array{{51, 4}, host, 1, {.buffers = 1}};
        {
            auto write = array.tryWrite();
            write->values()[0] = {9, 8, 7};
        }
        REQUIRE(!array.tryRead(), "abandoning a write does not publish a version");
        abandoned = array.tryWrite();
        REQUIRE(abandoned.has_value() && array.source().poolStats().allocations == 1);
        abandoned->values()[0] = {1, 2, 3};
    }
    rejects([&] { abandoned->publish(); });
    abandoned.reset();
}

TEST(Data_arrayChecksReceivedLeaseAndProducerFailure, Lattice::Fixture) {
    ::Transfer::Cpu::Provider host{{1}};
    Array array{{51, 5}, host, 1};
    auto write = array.tryWrite();
    write->values()[0] = {1, 2, 3};
    const auto snapshot = write->publish();
    rejects([&] { Data::Array<float>::Read wrong{snapshot.read()}; });

    auto failed = array.tryWrite();
    failed->values()[0] = {4, 5, 6};
    ::Transfer::CompletionSource produced;
    failed->publish({}, produced.completion());
    produced.fail(std::make_exception_ptr(Lattice::Exception<Array>("producer failed")));
    rejects([&] { (void)array.tryRead(); });
    Array::Read previous{snapshot.read()};
    REQUIRE((previous.values()[0] == Coordinate{1, 2, 3}), "a failed producer does not invalidate an old snapshot");
}

TEST(Data_arrayEmptyResource, Lattice::Fixture) {
    ::Transfer::Cpu::Provider host{{1}};
    Array array{{51, 6}, host, 0};
    auto write = array.tryWrite();
    REQUIRE(write.has_value() && write->values().empty());
    write->publish();
    auto read = array.tryRead();
    REQUIRE(read.has_value() && read->values().empty());
}

}
