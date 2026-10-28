#include <lattice-test/Tests.hpp>
// Plain data structures: no NodeSystem, builders or plugin loading in this executable.
#include <iostream>
#include <array>
#include <cstring>
#include <vector>
#include <stdexcept>
#include <string_view>
#include <Lattice/kernel/TableAPI.hpp>
#include <stddata/CSR.hpp>
#include <stddata/Color.hpp>
#include <stddata/Columns.hpp>
#include <stddata/NamedSoA.hpp>
#include <stddata/SoA.hpp>

namespace {
// clang-format off
struct Mass { using type = float; };
struct Charge { using type = int; };
// clang-format on
struct Velocity {
    struct X { using type = float; };
};

struct Force {
    struct X { using type = float; };
};

struct NamedVelocity {
    struct X {
        using type = float;
        static constexpr std::string_view name = "vx";
    };
};

template<class F>
void rejects(F&& fn) {
    bool failed = false;
    try {
        fn();
    } catch (const Lattice::ExceptionBase&) { failed = true; }
    REQUIRE((failed), "Expected a Lattice exception");
}

TEST(StdData_soaColumnsByName, Lattice::Fixture) {
    StdData::SoA soa;
    soa.addCol<Mass>();
    soa.addCol<Charge>();
    soa.resize(3);
    auto mass = soa.span<float>(Lattice::typeName<Mass>());
    mass[2] = 9.0f;
    REQUIRE((soa.at<Mass>(2) == 9.0f && mass.size() == 3), "named span writes the column");
    bool wrongType = false, missing = false;
    try {
        (void)soa.span<int>(Lattice::typeName<Mass>());
    } catch (const Lattice::ExceptionBase&) { wrongType = true; }
    try {
        (void)soa.span<float>("nope");
    } catch (const Lattice::ExceptionBase& e) {
        missing = std::string(e.what()).find(Lattice::typeName<Charge>()) != std::string::npos;
    }
    REQUIRE((wrongType && missing), "wrong type and missing name are reported, with the column list");
}

/// Columns are found by name, so two tags with one name ("X" of Velocity and Force) are
/// refused; a tag's own `name` keeps them apart.
TEST(StdData_soaColumnNamesAreUnique, Lattice::Fixture) {
    StdData::SoA soa;
    soa.addCol<Velocity::X>();
    rejects([&] { soa.addCol<Force::X>(); });
    soa.addCol<NamedVelocity::X>();
    REQUIRE((soa.span<float>("vx").data() == soa.getCol<NamedVelocity::X>()), "the tag's own name");
}

TEST(StdData_soaImplementsTableContract, Lattice::Fixture) {
    StdData::SoA soa;
    soa.addCol<Mass>();
    soa.addCol<Charge>();
    soa.resize(2);
    soa.at<Mass>(0) = 1.008f;
    soa.at<Mass>(1) = 4.003f;
    soa.at<Charge>(0) = 1;
    soa.at<Charge>(1) = 0;

    const Lattice::Table& table = soa;
    REQUIRE((table.rows() == 2), "rows");
    REQUIRE((table.columns() == 2), "columns");
    REQUIRE((table.column("Mass").type().is<float>()), "column type");
    REQUIRE((table.column("Mass").values<float>()[1] == 4.003f), "column values");
    REQUIRE((table.column("Charge").values<int>()[0] == 1), "second column");

    soa.removeCol<Mass>();
    REQUIRE((table.columns() == 1), "column removed");
    REQUIRE((table.column(0).name() == "Charge"), "remaining column");
    rejects([&] { soa.removeCol<Mass>(); });
}

TEST(StdData_soaAddsTypedRowsAndKeepsDataOnGrowth, Lattice::Fixture) {
    StdData::SoA soa;
    soa.addCol<Mass>();
    soa.addCol<Charge>();

    Lattice::Table& table = soa;
    REQUIRE((table.addRow(1.008f, int{1}) == 0), "first row");
    for (int i = 1; i < 100; ++i) table.addRow(float(i), i);
    REQUIRE((soa.at<Mass>(0) == 1.008f && soa.at<Charge>(0) == 1), "data survives relayout");
    REQUIRE((soa.at<Charge>(99) == 99), "last row");
    soa.swapRows(0, 99);
    REQUIRE((soa.at<Charge>(0) == 99 && soa.at<Mass>(99) == 1.008f), "swap rows");
    rejects([&] { table.addRow(1.0f); });
}

struct Symbol {
    using type = std::array<char, 8>;
    static constexpr std::string_view name = "Element";
};

TEST(StdData_namedSoAFindsRowsByName, Lattice::Fixture) {
    StdData::NamedSoA soa;
    soa.addCol<Symbol>();
    soa.addCol<Mass>();
    soa.setKey<Symbol>();
    const size_t h = soa.addRow("H");
    const size_t he = soa.addRow("He");
    soa.at<Mass>(he) = 4.003f;
    REQUIRE((soa.requireRow("He") == he && soa.find("H") == h), "named rows");
    REQUIRE((soa.hasRow("H") && !soa.hasRow("Li")), "has row");
    rejects([&] { (void)soa.requireRow("Li"); });
    rejects([&] { (void)soa.addRow("H"); });

    // The key is the data: a write through the plain Table contract moves the name.
    Lattice::Table& table = soa;
    const auto key = *table.findColumn("Element");
    const std::array<char, 8> li{'L', 'i'};
    table.write(key, h, li.data(), Lattice::tableType<std::array<char, 8>>());
    REQUIRE((soa.find("Li") == h && !soa.hasRow("H")), "the index follows a contract write");
    rejects([&] { table.write(key, he, li.data(), Lattice::tableType<std::array<char, 8>>()); });
    rejects([&] { table.write(1 - key, he, li.data(), Lattice::tableType<std::array<char, 8>>()); });
    soa.resize(1);
    REQUIRE((!soa.hasRow("He") && soa.hasRow("Li")), "removed rows leave the index");
}

TEST(StdData_csrGroupsValues, Lattice::Fixture) {
    StdData::CSR<uint32_t> csr;
    csr.resize(3, 3);
    csr.offsets()[0] = 0;
    csr.offsets()[1] = 1;
    csr.offsets()[2] = 3;
    csr.values()[0] = 7;
    csr.values()[1] = 8;
    csr.values()[2] = 9;
    REQUIRE((csr.size() == 2 && csr[0].size() == 1 && csr[1].size() == 2 && csr[1][1] == 9), "csr rows");
}

// clang-format off
struct X { using type = float; static constexpr std::string_view name = "x"; };
struct Kind { using type = uint32_t; static constexpr std::string_view name = "kind"; };
struct Tone { using type = StdData::Color; static constexpr std::string_view name = "tone"; };
struct Label { using type = std::array<char, 8>; static constexpr std::string_view name = "label"; };
// clang-format on

TEST(StdData_columnsBlock, Lattice::Fixture) {
    StdData::SoA table;
    table.addCol<X>();
    table.addCol<Kind>();
    table.addCol<Tone>();
    table.addCol<Label>();
    table.resize(5);
    for (size_t i = 0; i < 5; ++i) {
        table.span<X>()[i] = float(i) + 0.5f;
        table.span<Kind>()[i] = uint32_t(10 + i);
    }
    table.span<Tone>()[4] = {1, 2, 3, 4};

    const StdData::ColumnsBlock all{table};
    REQUIRE((all.schema().size() == 3 && all.schema()[2] == StdData::ColumnInfo{"tone", StdData::ColumnType::Color}),
            "every 32-bit column, text left out");
    std::vector<std::byte> bytes(all.bytes());
    all.write(bytes);
    StdData::ColumnsBlock::Header header;
    std::memcpy(&header, bytes.data(), sizeof(header));
    REQUIRE((header.rows == 5 && header.count == 3), "header: rows and columns");
    StdData::ColumnsBlock::Entry kind, tone;
    std::memcpy(&kind, bytes.data() + sizeof(header) + sizeof(kind), sizeof(kind));
    std::memcpy(&tone, bytes.data() + sizeof(header) + 2 * sizeof(tone), sizeof(tone));
    uint32_t third = 0;
    StdData::Color last;
    std::memcpy(&third, bytes.data() + 4 * kind.offset + 4 * 3, 4);
    std::memcpy(&last, bytes.data() + 4 * tone.offset + 4 * 4, 4);
    REQUIRE((third == 13 && last == StdData::Color{1, 2, 3, 4} && kind.offset % 4 == 0),
            "columns at word offsets from 16-byte boundaries");

    const std::array<std::string_view, 1> names{"kind"};
    REQUIRE((StdData::ColumnsBlock{table, names}.schema().size() == 1 &&
             StdData::ColumnsBlock{table, names}.schemaKey() != all.schemaKey()),
            "chosen columns, another schema");
    const std::array<std::string_view, 1> text{"label"};
    bool refused = false;
    try {
        StdData::ColumnsBlock{table, text};
    } catch (const Lattice::ExceptionBase&) { refused = true; }
    REQUIRE(refused, "a text column is not a block column");
}
}
