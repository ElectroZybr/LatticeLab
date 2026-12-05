#include <lattice-test/Tests.hpp>
#include <data/FieldInput.hpp>
#include <data/Publication.hpp>
#include <data/Rows.hpp>
#include <data/Table.hpp>
#include <transfercpu/Domain.hpp>
#include <array>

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
