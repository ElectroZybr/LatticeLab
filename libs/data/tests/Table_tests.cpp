#include <lattice-test/Tests.hpp>
#include <data/Buffer.hpp>
#include <data-cpu/Cpu.hpp>
#include <data/Input.hpp>
#include <data/Publication.hpp>
#include <data/Table.hpp>
#include <data/Uniform.hpp>
#include <lattice-tools/Color.hpp>
#include <transfer-cpu/Domain.hpp>
#include <array>
#include <cstdint>
#include <cstring>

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
struct Name {
    using type = std::array<char, 8>;
    static constexpr std::string_view name = "Name";
};
struct Kind { using type = uint8_t; };
struct Color { using type = Lattice::Rgba8; };
/// A row of a reference table: columns of different types in one field.
struct Element { using Columns = std::tuple<Name, Mass, Kind, Color>; };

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

} // namespace

TEST(Data_table_fields_keep_their_own_versions, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor}, other{{2}, executor};
    Data::Table atoms{{.parts = 2, .capacity = 100}};
    atoms.add<Pos>();
    atoms.add<Mass>();
    atoms.setRows(1, 10);
    REQUIRE((atoms.rows(1) == 10 && atoms.rows(0) == 0));
    auto& pos = atoms.field<Pos>(1);
    auto write = pos.write(host);
    const auto columns = Data::Cpu::write<Pos>(*write, atoms.rows(1));
    REQUIRE((columns.capacity() == 128 && columns.column<Pos::Y>().size() == 10),
            "capacity in whole blocks of 64 rows");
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
    REQUIRE((throws([&] { atoms.setRows(0, 129); })), "rows within capacity");
    REQUIRE((throws([&] { atoms.add<Pos>(); }) && throws([&] { atoms.field<int>(0); })));
    atoms.close();
    REQUIRE((atoms.idle()));
}

TEST(Data_table_fields_of_any_columns_grow_with_their_rows, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Data::Table table{{.parts = 1, .capacity = 3}};
    const auto element = table.add<Element>();
    const auto runtime = table.add("extra", {{"weight", Data::typeDesc<double>()}});
    REQUIRE((table.capacity() == 64 && table.schema(element).columns.size() == 4 &&
             table.schema(element).offset(1) == 8 * 64 && table.schema(element).header() == (8 + 4 + 1 + 4) * 64),
            "columns in blocks of the capacity, the header after them");
    REQUIRE((table.find("extra") == runtime && table.name(element) == "Element"));
    table.setRows(0, 2);
    auto write = table.field<Element>(0).write(host);
    const auto view = Data::Cpu::write<Element>(*write, 2);
    view.column<Mass>()[1] = 7.5f;
    view.column<Kind>()[1] = 3;
    const auto old = table.field<Element>(0).publish(std::move(*write)).read();
    const auto first = table.schema(element);
    Data::Cpu::grow(table, 100, host);
    REQUIRE((table.capacity() == 128 && table.schema(element).capacity == 128));
    const auto grown = Data::Cpu::latest(table.field<Element>(0));
    const auto columns = Data::Cpu::columns(*grown, table.schema(element));
    REQUIRE((columns.rows() == 2 && columns.column<float>(1)[1] == 7.5f && columns.column<uint8_t>(2)[1] == 3),
            "the rows in the new layout");
    REQUIRE((Data::Cpu::columns(old, first).column<float>(1)[1] == 7.5f), "the old version in its own layout");
    REQUIRE((table.schemas(element)->find(first.key()) && table.schemas(element)->find(table.schema(element).key())),
            "readers find the schema of either layout");
    REQUIRE((throws([&] { (void)columns.column<int>(1); })), "a column of another type");
    REQUIRE((throws([&] { (void)Data::Cpu::read<Pos>(old, 1); })), "a field lease of another tag");
    std::array<std::byte, 8> tiny{};
    REQUIRE((throws([&] { (void)Data::FieldView<Pos, const std::byte>{tiny, 0}; })), "undersized buffer rejected");
    table.close();
}

TEST(Data_field_input_reads_the_latest_version_elsewhere, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor}, other{{2}, executor};
    Data::Table elements{{.parts = 1, .capacity = 2}};
    elements.add<Element>();
    Data::FieldInput input{elements, 0, 0, other};
    elements.setRows(0, 1);
    {
        auto write = elements.field<Element>(0).write(host);
        auto view = Data::Cpu::write<Element>(*write, 1);
        view.column<Name>()[0] = {'H', '\0'};
        view.column<Mass>()[0] = 2.0f;
        elements.field<Element>(0).publish(std::move(*write));
    }
    for (int i = 0; i < 10 && !input.read(); ++i) other.serve();
    auto version = input.read();
    REQUIRE((version.has_value() && input.schema().columns.size() == 4), "delivered");
    const auto bytes = Transfer::Cpu::map(*version->lease());
    uint32_t rows = 0;
    float delivered = 0;
    std::memcpy(&rows, bytes.data() + version->header(), 4);
    std::memcpy(&delivered, bytes.data() + version->offset(1), 4);
    REQUIRE((rows == 1 && delivered == 2.0f && version->capacity() == elements.capacity()),
            "rows in the header, the column at its offset");
    version.reset();
    input.close();
    REQUIRE((input.idle()), "closed once its versions are released");
    elements.close();
}

TEST(Data_publication_gives_readers_the_published_versions, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor}, other{{2}, executor};
    Data::Table atoms{{.parts = 2, .capacity = 4}};
    const auto pos = atoms.add<Pos>({.buffers = 4});
    atoms.setRows(1, 2);
    const auto write = [&](float x) {
        auto lease = atoms.field<Pos>(1).write(host);
        Data::Cpu::write<Pos>(*lease, 2).column<Pos::X>()[0] = x;
        return atoms.field<Pos>(1).publish(std::move(*lease)).stamp();
    };
    Data::Publication published{atoms, {pos}};
    Data::FieldInput input{published, pos, 1, other};
    const auto first = write(1.0f);
    const auto working = Transfer::Cpu::map(atoms.field<Pos>(1).source().latest()->read()).data();
    published.publish();
    write(2.0f); // a working version of the step
    for (int i = 0; i < 4; ++i) other.serve();
    REQUIRE((input.read() && input.read()->stamp() == first), "only the published version");
    const auto x = [&] {
        float value = 0;
        std::memcpy(&value, Transfer::Cpu::map(*input.read()->lease()).data(), 4);
        return value;
    };
    REQUIRE((x() == 1.0f));
    REQUIRE((Transfer::Cpu::map(published.source(pos, 1).latest()->read()).data() == working),
            "the published version is the working buffer itself: no copy in the domain of the versions");
    const auto third = write(3.0f);
    published.publish();
    for (int i = 0; i < 4; ++i) other.serve();
    REQUIRE((input.read()->stamp() == third && x() == 3.0f), "the next point");
    input.close();
    published.close();
    REQUIRE((input.idle() && published.idle()));
    atoms.close();
}

namespace {
struct Quat {
    // clang-format off
    struct X { using type = float; static constexpr std::string_view name = "qx"; };
    struct Y { using type = float; static constexpr std::string_view name = "qy"; };
    struct Z { using type = float; static constexpr std::string_view name = "qz"; };
    struct W { using type = float; static constexpr std::string_view name = "qw"; };
    // clang-format on
    using Columns = std::tuple<X, Y, Z, W>;
};
struct TestUniformParams {
    float dt = 0.01f;
    uint32_t steps = 1;
};
static_assert(Data::Field<Pos>::uniform && Data::Field<Mass>::uniform && Data::Field<Quat>::uniform);
static_assert(!Data::Field<Element>::uniform);
static_assert(std::is_same_v<Data::Field<Pos>::ValueType, float>);
static_assert(Data::WgslUniformCompatible<TestUniformParams>);
} // namespace

TEST(Data_uniform_and_heterogeneous_field_access, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Data::Table table{{.parts = 1, .capacity = 16}};
    const auto posId = table.add<Pos>({.buffers = 2}, Data::ResourceRole::State);
    const auto qId = table.add<Quat>({.buffers = 2}, Data::ResourceRole::Transient);
    table.add<Mass>();
    table.add<Element>();
    table.setMeta(0, {.owned = 4, .total = 6});
    REQUIRE((table.role(posId) == Data::ResourceRole::State && table.role(qId) == Data::ResourceRole::Transient));
    REQUIRE((table.rows(0) == 4 && table.meta(0).total == 6));
    REQUIRE((table.findByTypeKey(Lattice::typeKey<Pos>()) == posId));

    // Uniform FieldView accessors
    auto posWrite = table.field<Pos>(0).write(host);
    auto posView = Data::Cpu::write<Pos>(*posWrite, 6);
    for (size_t a = 0; a < posView.ColumnCount; ++a)
        for (size_t i = 0; i < 6; ++i) posView.column(a)[i] = float(a * 10 + i);
    const auto [px, py, pz] = posView.columns();
    REQUIRE((px[2] == 2.0f && py[3] == 13.0f && pz[5] == 25.0f));
    REQUIRE(throws([&] { (void)posView.column(3); }), "out-of-range axis rejected");

    // Scalar FieldView::column()
    auto massWrite = table.field<Mass>(0).write(host);
    auto massView = Data::Cpu::write<Mass>(*massWrite, 4);
    massView.column()[2] = 3.5f;
    REQUIRE(massView.column()[2] == 3.5f);

    // Heterogeneous FieldView::columns() returns tuple; column<I>() preserves types
    auto elemWrite = table.field<Element>(0).write(host);
    auto elemView = Data::Cpu::write<Element>(*elemWrite, 2);
    auto [names, masses, kinds, colors] = elemView.columns();
    masses[1] = 9.0f;
    kinds[1] = 7;
    REQUIRE((elemView.column<1>()[1] == 9.0f && elemView.column<2>()[1] == 7));
    (void)names;
    (void)colors;

    // Data::Cpu::Field const-correctness
    auto rawBytes = Transfer::Cpu::map(*posWrite);
    Data::Cpu::Field<Pos> mutField{rawBytes.data(), rawBytes.size(), table.meta(0)};
    mutField.column(1)[0] = 42.0f;
    const auto& constField = mutField;
    static_assert(std::is_same_v<decltype(constField.column(0)), std::span<const float>>);
    static_assert(std::is_same_v<decltype(mutField.column(0)), std::span<float>>);
    REQUIRE((constField.ownedRows() == 4 && constField.totalRows() == 6 && constField.column(1)[0] == 42.0f));

    // Data::Buffer and Data::Uniform<T> without Runtime&
    Data::Buffer buf{{.parts = 2, .bytes = 64, .alignment = 64, .schema = 1}};
    buf.setMeta(1, {.owned = 3, .total = 5});
    REQUIRE((buf.parts() == 2 && buf.meta(1).total == 5 && buf.aliveToken()->load()));
    buf.close();

    Data::Uniform<TestUniformParams> params{{.dt = 0.005f, .steps = 10}};
    REQUIRE((params.value().dt == 0.005f && params.buffer().bytes() == 16));
    Data::Cpu::sync(params, host);
    REQUIRE(params.syncedRevision() == params.hostRevision());
    params.set({.dt = 0.002f, .steps = 20});
    Data::Cpu::sync(params, host);
    REQUIRE((Data::Cpu::read(params, host).dt == 0.002f && params.value().steps == 20));
    params.buffer().close();
    table.close();
}
