#include <lattice-test/Tests.hpp>
#include <data/Table.hpp>
#include <data/TableInput.hpp>
#include <transfer/Link.hpp>
#include <transfercpu/Domain.hpp>
#include <transfercpu/Transport.hpp>
#include <optional>

namespace {
// clang-format off
struct X { using type = float; static constexpr std::string_view name = "x"; };
struct Y { using type = float; static constexpr std::string_view name = "y"; };
struct Kind { using type = uint32_t; static constexpr std::string_view name = "kind"; };
struct Speed { using type = float; static constexpr std::string_view name = "speed"; };
// clang-format on

template<class F>
bool rejects(F&& action) {
    try {
        action();
    } catch (const Lattice::ExceptionBase&) { return true; }
    return false;
}

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

TEST(Data_tableBuffersAlternateWhileReadersHold, Lattice::Fixture) {
    Transfer::Cpu::Provider host{{1}};
    Data::Table table{{71, 1}, host, 8};
    const auto x = table.add<X>();
    const auto kind = table.add<Kind>();
    REQUIRE(rejects([&] { table.add<X>(); }), "a column name once");
    auto write = table.tryWrite(3);
    for (size_t i = 0; i < 3; ++i) write->column(x)[i] = float(i), write->column(kind)[i] = uint32_t(10 + i);
    write->publish();
    auto first = table.tryRead();
    REQUIRE(first && first->rows() == 3 && first->column(x)[2] == 2.0f && first->column(kind)[1] == 11);
    // The next version goes to the other buffer: the reader of the first keeps its values.
    auto next = table.tryWrite(3);
    REQUIRE(next.has_value(), "a second buffer while the first is read");
    next->column(x)[2] = 7.0f;
    next->publish();
    REQUIRE(first->column(x)[2] == 2.0f && table.tryRead()->column(x)[2] == 7.0f);
    REQUIRE(!table.tryWrite(3), "both buffers held: the old reader and the latest version");
    first.reset();
    REQUIRE(table.tryWrite(3).has_value(), "a released reader frees its buffer");
    REQUIRE(rejects([&] { table.tryWrite(9); }), "rows within the capacity");
}

TEST(Data_tableColumnsAtRunTimeKeepIndices, Lattice::Fixture) {
    Transfer::Cpu::Provider host{{1}};
    Data::Table table{{71, 2}, host, 4};
    const auto x = table.add<X>();
    const auto y = table.add<Y>();
    auto write = table.tryWrite(1);
    write->column(y)[0] = 5.0f;
    const auto old = write->publish();
    auto oldRead = table.tryRead();
    // A new column is a new layout: the next version starts a new epoch, the old one stays whole.
    const auto speed = table.add<Speed>();
    auto wider = table.tryWrite(1);
    wider->column(speed)[0] = 3.0f;
    wider->column(y)[0] = 6.0f;
    const auto newer = wider->publish();
    REQUIRE(newer.stamp().version.epoch == old.stamp().version.epoch + 1);
    REQUIRE(oldRead->column(y)[0] == 5.0f && table.tryRead()->column(speed)[0] == 3.0f);
    REQUIRE(rejects([&] { oldRead->column(speed); }), "the old version has no such column");
    // A removed column leaves its index: the others keep theirs.
    table.remove(x);
    REQUIRE(!table.find<X>() && table.find<Y>()->index == y.index && table.find<Speed>()->index == speed.index);
}

TEST(Data_tableProjectionMovesItsColumns, Lattice::Fixture) {
    Transfer::Cpu::Provider host{{1}}, other{{2}};
    Data::Table table{{71, 3}, host, 4};
    const auto x = table.add<X>();
    const auto y = table.add<Y>();
    const auto kind = table.add<Kind>();
    const auto view = table.projection(kind, x); // any order: parts go in source order
    Transfer::Cpu::Transport transport;
    Inline executor;
    Transfer::Link link{table.source(), other, transport, executor, {.projection = view.transfer()}};
    auto write = table.tryWrite(2);
    for (size_t i = 0; i < 2; ++i) write->column(x)[i] = float(i + 1), write->column(y)[i] = 9.0f;
    write->column(kind)[1] = 4;
    write->publish();
    auto read = view.read(*link.tryRead());
    REQUIRE(read.rows() == 2 && read.column(x)[1] == 2.0f && read.column(kind)[1] == 4);
    REQUIRE(rejects([&] { read.column(y); }), "y is not in the projection");
    REQUIRE(link.stats().copiedBytes == 64 + 4 * 4 * 2, "the header and two columns of the capacity");
    // The table grows: its columns move, and the Link projects the new layout by the same rule.
    table.reserve(16);
    auto grown = table.tryWrite(10);
    grown->column(x)[9] = 42.0f;
    grown->column(kind)[9] = 7;
    grown->publish();
    auto after = view.read(*link.tryRead());
    REQUIRE(after.rows() == 10 && after.column(x)[9] == 42.0f && after.column(kind)[9] == 7);
    REQUIRE(read.column(x)[1] == 2.0f, "the reader of the older layout keeps its version");
    link.close();
}

// The reader names columns once; the table grows and gains a column, the reader goes on.
TEST(Data_tableInputFollowsLayouts, Lattice::Fixture) {
    Transfer::Cpu::Provider host{{1}};
    Data::Table table{{71, 4}, host, 4};
    const auto x = table.add<X>();
    const auto y = table.add<Y>();
    const auto kind = table.add<Kind>();
    Inline executor;
    Transfer::Cpu::Domain consumer{{2}, executor};
    Data::TableInput input{table.source(), table.projection(kind, x), consumer};
    REQUIRE(!input.latest() && !input.tryRead(), "nothing before the first version");
    auto write = table.tryWrite(2);
    for (size_t i = 0; i < 2; ++i) write->column(x)[i] = float(i + 1), write->column(y)[i] = 9.0f;
    write->column(kind)[1] = 4;
    write->publish();
    consumer.progress();
    auto version = input.latest();
    REQUIRE(version && version->capacity() == 4);
    REQUIRE(version->offset(0) == 64 && version->offset(1) == 64 + 4 * 4, "x, then kind, packed after the header");
    REQUIRE(input.stats().copiedBytes == 64 + 4 * 4 * 2, "only the view's columns move");
    auto read = input.tryRead();
    REQUIRE(read->rows() == 2 && read->column(x)[1] == 2.0f && read->column(kind)[1] == 4);
    REQUIRE(rejects([&] { read->column(y); }), "y is not in the view");

    table.reserve(16);
    table.add<Speed>();
    auto grown = table.tryWrite(10);
    grown->column(x)[9] = 42.0f;
    grown->column(kind)[9] = 7;
    grown->publish();
    consumer.progress();
    auto after = input.latest();
    REQUIRE(after->capacity() == 16 && after->offset(1) == 64 + 16 * 4, "the placement of the new layout");
    REQUIRE(input.tryRead()->column(x)[9] == 42.0f && input.tryRead()->column(kind)[9] == 7);
    REQUIRE(version->capacity() == 4 && read->column(x)[1] == 2.0f, "an older version keeps its own");

    input.close();
    REQUIRE(!input.idle(), "versions given out are still held");
    version.reset();
    read.reset();
    after.reset();
    REQUIRE(input.idle(), "idle once the last one is released");
}
}
