#include <lattice-test/Tests.hpp>
#include <data/FieldInput.hpp>
#include <data/Publication.hpp>
#include <data/Rows.hpp>
#include <data/Table.hpp>
#include <data/TableAdapter.hpp>
#include <transfercpu/Domain.hpp>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>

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
struct Color { using type = Data::Color; };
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

}

// A field of a part is its own versions: writing positions of one part touches neither its
// other fields nor other parts, and another domain reads the columns where they were written.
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

// Columns of different types share one field: each in its block, the header after them; a
// field of columns known only at run time is the same; more capacity keeps the rows.
TEST(Data_table_fields_of_any_columns_grow_with_their_rows, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Data::Table table{{.parts = 1, .capacity = 3}};
    const auto element = table.add<Element>();
    const auto runtime = table.add("extra", {{"weight", Lattice::tableType<double>()}});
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
    table.reserve(100, host);
    REQUIRE((table.capacity() == 128 && table.schema(element).capacity == 128));
    const auto grown = Data::Cpu::latest(table.field<Element>(0));
    const auto columns = Data::Cpu::columns(*grown, table.schema(element));
    REQUIRE((columns.rows() == 2 && columns.column<float>(1)[1] == 7.5f && columns.column<uint8_t>(2)[1] == 3),
            "the rows in the new layout");
    REQUIRE((Data::Cpu::columns(old, first).column<float>(1)[1] == 7.5f), "the old version in its own layout");
    REQUIRE((table.schemas(element)->find(first.key()) && table.schemas(element)->find(table.schema(element).key())),
            "readers find the schema of either layout");
    REQUIRE((throws([&] { (void)columns.column<int>(1); })), "a column of another type");
    table.close();
}

namespace {
/// A reference table as the CLI and a loader see it.
struct Elements : Data::Rows {
    explicit Elements(Transfer::DomainAPI& memory) : Rows(memory, 2) {
        add<Element>();
        setKey<Name>();
    }
};
}

// A table of one part is a Lattice::Table: rows by name, cells written through the contract;
// every write is a new version of its field, a reader of the old one keeps it unchanged.
TEST(Data_rows_are_a_lattice_table_of_versions, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Elements elements{host};
    REQUIRE((elements.rows() == 0 && elements.columns() == 4 && elements.column(1).name() == "Mass"));
    const size_t h = elements.addRow("H");
    const float mass = 1.008f;
    elements.write(1, h, &mass, Lattice::tableType<float>());
    auto& versions = elements.table().field<Element>(0);
    const auto before = Data::Cpu::latest(versions);
    const size_t he = elements.addRow("He");
    const float helium = 4.0f;
    elements.write(1, he, &helium, Lattice::tableType<float>());
    for (int i = 0; i < 70; ++i) (void)elements.addRow("X" + std::to_string(i));
    REQUIRE((elements.requireRow("He") == 1 && elements.at<Mass>(elements.requireRow("H")) == 1.008f &&
             elements.at<Mass>(1) == 4.0f && elements.rows() == 72 && elements.table().capacity() >= 72),
            "rows by name; growing past the capacity keeps them");
    const auto oldSchema = elements.table().schemas(0)->find(before->storage().layout().schema);
    REQUIRE((oldSchema && Data::Cpu::columns(*before, *oldSchema).rows() == 1),
            "a reader keeps its version and finds its schema");
    REQUIRE((throws([&] { (void)elements.addRow("H"); }) && throws([&] { (void)elements.requireRow("Li"); })));
    const auto name = elements.column(0).element(1);
    REQUIRE((std::string_view(static_cast<const char*>(name)) == "He"));
    elements.resize(1);
    REQUIRE((elements.rows() == 1 && !elements.hasRow("He")), "fewer rows forget their names");
    elements.table().close();
}

// Cells of a reference table as values (Lattice::Table::cell/set), as the inspector and the loader see them: a color
// as "#rrggbb(aa)", the key column keeps its rows unique, a refused value leaves the cell as it was.
TEST(Data_rows_cells_read_and_write_as_values, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Elements elements{host};
    const size_t h = elements.addRow("H");
    (void)elements.addRow("He");
    elements.set(3, h, Lattice::Value{"#FF8000"});
    REQUIRE((elements.at<Color>(h) == Data::Color{255, 128, 0, 255} &&
             elements.cell(3, h).get<std::string>() == "#ff8000"));
    elements.set(3, h,
                 Lattice::Value{Lattice::Array{Lattice::Value{1.0}, Lattice::Value{0.0}, Lattice::Value{0.0},
                                               Lattice::Value{0.5}}});
    REQUIRE((elements.cell(3, h).get<std::string>() == "#ff000080"), "alpha shows when not opaque");
    elements.set(1, h, Lattice::Value{1.008});
    REQUIRE((elements.at<Mass>(h) == 1.008f && elements.cell(1, h).get<double>() == 1.008));
    REQUIRE((throws([&] { elements.set(3, h, Lattice::Value{"red"}); }) &&
             throws([&] { elements.set(2, h, Lattice::Value{int64_t{300}}); }) &&
             throws([&] { elements.set(0, h, Lattice::Value{"He"}); })));
    REQUIRE((elements.cell(0, h).get<std::string>() == "H" && elements.requireRow("He") == 1),
            "a refused key keeps the row and its name");
    elements.set(0, h, Lattice::Value{"Li"});
    REQUIRE((elements.requireRow("Li") == h && !elements.hasRow("H")));
    elements.table().close();
}

// A reader in another domain gets the latest version of a field and its schema: rows from the
// header, columns where that version's layout puts them.
TEST(Data_field_input_reads_the_latest_version_elsewhere, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor}, other{{2}, executor};
    Elements elements{host};
    Data::FieldInput input{elements.table(), 0, 0, other};
    (void)elements.addRow("H");
    const float mass = 2.0f;
    elements.write(1, 0, &mass, Lattice::tableType<float>());
    for (int i = 0; i < 10 && !input.latest(); ++i) other.serve();
    auto version = input.latest();
    REQUIRE((version.has_value() && input.schema().columns.size() == 4), "delivered");
    const auto bytes = Transfer::Cpu::map(*version->lease());
    uint32_t rows = 0;
    float delivered = 0;
    std::memcpy(&rows, bytes.data() + version->header(), 4);
    std::memcpy(&delivered, bytes.data() + version->offset(1), 4);
    REQUIRE((rows == 1 && delivered == 2.0f && version->capacity() == elements.table().capacity()),
            "rows in the header, the column at its offset");
    version.reset();
    input.close();
    REQUIRE((input.idle()), "closed once its versions are released");
    elements.table().close();
}

// Readers of a publication see the versions of its points, not every working version: one
// written after publish() reaches them only at the next publish().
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
    Data::Publication published{atoms, {pos}, host};
    Data::FieldInput input{published, pos, 1, other};
    const auto first = write(1.0f);
    const auto working = Transfer::Cpu::map(atoms.field<Pos>(1).source().latest()->read()).data();
    published.publish();
    write(2.0f); // a working version of the step
    for (int i = 0; i < 4; ++i) other.serve();
    REQUIRE((input.latest() && input.latest()->lease()->stamp() == first), "only the published version");
    const auto x = [&] {
        float value = 0;
        std::memcpy(&value, Transfer::Cpu::map(*input.latest()->lease()).data(), 4);
        return value;
    };
    REQUIRE((x() == 1.0f));
    REQUIRE((Transfer::Cpu::map(published.source(pos, 1).latest()->read()).data() == working),
            "the published version is the working buffer itself: no copy in the domain of the versions");
    const auto third = write(3.0f);
    published.publish();
    for (int i = 0; i < 4; ++i) other.serve();
    REQUIRE((input.latest()->lease()->stamp() == third && x() == 3.0f), "the next point");
    input.close();
    published.close();
    REQUIRE((input.idle() && published.idle()));
    atoms.close();
}

// One TableAdapter merges all parts in order, reads windows without pinning buffers across calls,
// and publishes updated field versions without starving 2-buffer fields.
TEST(Data_table_adapter_reads_and_writes_across_parts, Lattice::Fixture) {
    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Data::Table table{{.parts = 3, .capacity = 8}};
    table.add<Pos>({.buffers = 2});
    table.add<Mass>({.buffers = 2});
    table.setRows(0, 3);
    table.setRows(1, 0);
    table.setRows(2, 2);

    auto writePart = [&](size_t part, size_t n, float base) {
        auto pos = table.field<Pos>(part).write(host);
        auto posView = Data::Cpu::write<Pos>(*pos, n);
        for (size_t i = 0; i < n; ++i) {
            posView.column<Pos::X>()[i] = base + float(i);
            posView.column<Pos::Y>()[i] = base * 10.0f;
            posView.column<Pos::Z>()[i] = 0.0f;
        }
        table.field<Pos>(part).publish(std::move(*pos));
        auto mass = table.field<Mass>(part).write(host);
        auto massView = Data::Cpu::write<Mass>(*mass, n);
        for (size_t i = 0; i < n; ++i) massView.column<Mass>()[i] = float(part + 1);
        table.field<Mass>(part).publish(std::move(*mass));
    };
    writePart(0, 3, 1.0f);
    writePart(2, 2, 100.0f);

    int notifications = 0;
    Data::TableAdapter adapter{table, host, [&] { ++notifications; }};
    REQUIRE(adapter.rows() == 5);
    REQUIRE(adapter.columns() == 4);
    REQUIRE(!adapter.column(0).hostAccessible());
    REQUIRE(adapter.columnReadable(0));
    REQUIRE(adapter.columnEditable(3));

    const auto win = adapter.readRows({.firstRow = 2, .rowCount = 3});
    REQUIRE(win.size() == 3);
    REQUIRE(win[0].get<Lattice::Array>()[0].get<double>() == 3.0);
    REQUIRE(win[0].get<Lattice::Array>()[3].get<double>() == 1.0);
    REQUIRE(win[1].get<Lattice::Array>()[0].get<double>() == 100.0);
    REQUIRE(win[2].get<Lattice::Array>()[0].get<double>() == 101.0);
    REQUIRE(win[2].get<Lattice::Array>()[3].get<double>() == 3.0);

    // Repeated edits over a 2-buffer field must not starve Transfer::Versions.
    adapter.set(0, 3, Lattice::Value{42.5});
    adapter.set(3, 4, Lattice::Value{7.25});
    adapter.set(0, 3, Lattice::Value{43.5});
    REQUIRE(notifications == 3);
    REQUIRE(adapter.cell(0, 3).get<double>() == 43.5);
    REQUIRE(adapter.cell(1, 3).get<double>() == 1000.0);
    REQUIRE(adapter.cell(3, 4).get<double>() == 7.25);

    adapter.resize(6);
    REQUIRE((adapter.rows() == 6 && table.rows(2) == 3));
    REQUIRE(adapter.cell(0, 5).get<double>() == 0.0);
    adapter.resize(2);
    REQUIRE((adapter.rows() == 2 && table.rows(0) == 2 && table.rows(1) == 0 && table.rows(2) == 0));
    REQUIRE(adapter.cell(0, 1).get<double>() == 2.0);
    REQUIRE(throws([&] { (void)adapter.cell(0, 2); }));
    table.close();
}

TEST(Data_table_adapter_binary_window_and_stamp, Lattice::Fixture) {
    struct Score { using type = double; };
    struct Delta { using type = int32_t; };
    struct Active { using type = bool; };
    struct IdCol { using type = uint32_t; };
    struct BigId { using type = int64_t; };
    struct Tint { using type = Data::Color; };
    struct Opaque { uint8_t bytes[3]{}; };
    struct RawCol { using type = Opaque; };
    struct BinFields { using Columns = std::tuple<Pos::X, Score, Delta, IdCol, BigId, Active, Tint, RawCol>; };

    Inline executor;
    Transfer::Cpu::Domain host{{1}, executor};
    Data::Table table{{.parts = 1, .capacity = 8}};
    table.add<BinFields>({.buffers = 3});
    table.setRows(0, 3);
    {
        auto w = table.field<BinFields>(0).write(host);
        auto v = Data::Cpu::write<BinFields>(*w, 3);
        v.column<Pos::X>()[0] = 1.5f;
        v.column<Pos::X>()[1] = 2.5f;
        v.column<Pos::X>()[2] = 3.5f;
        v.column<Score>()[0] = 0.25;
        v.column<Score>()[1] = 0.5;
        v.column<Score>()[2] = 0.75;
        v.column<Delta>()[0] = -1;
        v.column<Delta>()[1] = -2;
        v.column<Delta>()[2] = -3;
        v.column<IdCol>()[0] = 10u;
        v.column<IdCol>()[1] = 20u;
        v.column<IdCol>()[2] = 30u;
        v.column<BigId>()[0] = 100;
        v.column<BigId>()[1] = 200;
        v.column<BigId>()[2] = 300;
        v.column<Active>()[0] = true;
        v.column<Active>()[1] = false;
        v.column<Active>()[2] = true;
        v.column<Tint>()[0] = Data::Color{1, 2, 3, 255};
        v.column<Tint>()[1] = Data::Color{4, 5, 6, 128};
        v.column<Tint>()[2] = Data::Color{7, 8, 9, 255};
        table.field<BinFields>(0).publish(std::move(*w));
    }

    Data::TableAdapter adapter{table, host};
    std::vector<std::byte> out;
    uint64_t stamp = 0;
    REQUIRE(adapter.readBinaryWindow({.firstRow = 1, .rowCount = 2}, out, stamp));
    REQUIRE(stamp != 0);
    REQUIRE(out.size() >= 32);

    uint32_t words[6]{};
    std::memcpy(words, out.data(), sizeof(words));
    REQUIRE((words[0] == 3 && words[1] == 1 && words[2] == 2 && words[3] == 8 && words[4] == 0 && words[5] == 8));
    const size_t headerBytes = (24 + 8 + 7) & ~size_t{7};
    REQUIRE(headerBytes == 32);
    REQUIRE(static_cast<Lattice::BinaryColumnType>(out[24]) == Lattice::BinaryColumnType::F32);
    REQUIRE(static_cast<Lattice::BinaryColumnType>(out[25]) == Lattice::BinaryColumnType::F64);
    REQUIRE(static_cast<Lattice::BinaryColumnType>(out[26]) == Lattice::BinaryColumnType::I32);
    REQUIRE(static_cast<Lattice::BinaryColumnType>(out[27]) == Lattice::BinaryColumnType::U32);
    REQUIRE(static_cast<Lattice::BinaryColumnType>(out[28]) == Lattice::BinaryColumnType::I64);
    REQUIRE(static_cast<Lattice::BinaryColumnType>(out[29]) == Lattice::BinaryColumnType::Bool);
    REQUIRE(static_cast<Lattice::BinaryColumnType>(out[30]) == Lattice::BinaryColumnType::Rgba8);
    REQUIRE(static_cast<Lattice::BinaryColumnType>(out[31]) == Lattice::BinaryColumnType::Null);

    size_t cursor = headerBytes;
    float xs[2]{};
    std::memcpy(xs, out.data() + cursor, sizeof(xs));
    REQUIRE((xs[0] == 2.5f && xs[1] == 3.5f));
    cursor += 8;

    double scores[2]{};
    std::memcpy(scores, out.data() + cursor, sizeof(scores));
    REQUIRE((scores[0] == 0.5 && scores[1] == 0.75));
    cursor += 16;

    int32_t deltas[2]{};
    std::memcpy(deltas, out.data() + cursor, sizeof(deltas));
    REQUIRE((deltas[0] == -2 && deltas[1] == -3));
    cursor += 8;

    uint32_t ids[2]{};
    std::memcpy(ids, out.data() + cursor, sizeof(ids));
    REQUIRE((ids[0] == 20u && ids[1] == 30u));
    cursor += 8;

    int64_t bigs[2]{};
    std::memcpy(bigs, out.data() + cursor, sizeof(bigs));
    REQUIRE((bigs[0] == 200 && bigs[1] == 300));
    cursor += 16;

    REQUIRE((static_cast<uint8_t>(out[cursor]) == 0 && static_cast<uint8_t>(out[cursor + 1]) == 1));
    cursor += 8;

    Data::Color c1{};
    std::memcpy(&c1, out.data() + cursor + 4, 4);
    REQUIRE((c1.r == 7 && c1.g == 8 && c1.b == 9 && c1.a == 255));

    // Identical window & snapshot keeps stamp and yields empty output.
    const uint64_t prevStamp = stamp;
    REQUIRE(adapter.readBinaryWindow({.firstRow = 1, .rowCount = 2}, out, stamp));
    REQUIRE(out.empty());
    REQUIRE(stamp == prevStamp);

    // Mutating triggers a fresh stamp and payload.
    adapter.set(0, 1, Lattice::Value{9.25});
    REQUIRE(adapter.readBinaryWindow({.firstRow = 1, .rowCount = 2}, out, stamp));
    REQUIRE(!out.empty());
    REQUIRE(stamp != prevStamp);

    table.close();
}
