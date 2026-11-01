#include <lattice-test/Tests.hpp>
#include <data/Parts.hpp>
#include <transfercpu/Domain.hpp>

namespace {

struct Pos {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "x"; };
    struct Y { using type = float; static constexpr std::string_view name = "y"; };
    struct Z { using type = float; static constexpr std::string_view name = "z"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z>;
};
struct Mass { using type = float; };

class Inline final : public Transfer::ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

template<class F>
bool throws(F f) {
    try {
        f();
    } catch (const Lattice::ExceptionBase&) { return true; }
    return false;
}

static_assert(Data::Field<Pos>::columns == 3 && Data::Field<Mass>::columns == 1);
static_assert(Data::Field<Pos>::index<Pos::Y>() == 1);

}

// A field of a part is its own versions: writing positions of one part touches neither its
// other fields nor other parts, and another domain reads the columns where they were written.
TEST(Data_parts_fields_keep_their_own_versions, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor}, other{{2}, executor};
    Data::Parts atoms{{.parts = 2, .capacity = 100}};
    atoms.add<Pos>();
    atoms.add<Mass>();
    atoms.setRows(1, 10);
    REQUIRE((atoms.rows(1) == 10 && atoms.rows(0) == 0));
    auto& pos = atoms.field<Pos>(1);
    auto write = pos.write(host);
    const auto columns = Data::Cpu::write<Pos>(*write, atoms.rows(1));
    REQUIRE((columns.capacity() == 100 && columns.column<Pos::Y>().size() == 10));
    for (size_t i = 0; i < 10; ++i) {
        columns.column<Pos::X>()[i] = float(i);
        columns.column<Pos::Y>()[i] = 100.0f + float(i);
        columns.column<Pos::Z>()[i] = 200.0f + float(i);
    }
    const auto version = pos.publish(std::move(*write));
    const auto there = pos.read(version, other);
    there.completion().requireReady();
    const auto read = Data::Cpu::read<Pos>(there.read(), atoms.rows(1));
    REQUIRE(
        (read.column<Pos::X>()[3] == 3.0f && read.column<Pos::Y>()[3] == 103.0f && read.column<Pos::Z>()[9] == 209.0f),
        "every column in its own block");
    REQUIRE((!atoms.field<Mass>(1).source().latest() && !atoms.field<Pos>(0).source().latest()),
            "other fields and other parts keep no new version");
    REQUIRE((throws([&] { atoms.setRows(0, 101); })), "rows within capacity");
    REQUIRE((throws([&] { atoms.add<Pos>(); }) && throws([&] { atoms.field<int>(0); })));
    atoms.close();
    REQUIRE((atoms.idle()));
}
