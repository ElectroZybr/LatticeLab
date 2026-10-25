#include <lattice-test/Tests.hpp>
// Plain data structures: no NodeSystem, builders or plugin loading in this executable.
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <Lattice/kernel/TableAPI.hpp>
#include <stddata/CSR.hpp>
#include <stddata/NamedSoA.hpp>
#include <stddata/SoA.hpp>

namespace {
struct Mass { using type = float; };
struct Charge { using type = int; };
struct Velocity { struct X { using type = float; }; };
struct Force { struct X { using type = float; }; };
struct NamedVelocity { struct X { using type = float; static constexpr std::string_view name = "vx"; }; };

template<class F> void rejects(F&& fn) {
    bool failed = false;
    try { fn(); } catch (const Lattice::ExceptionBase&) { failed = true; }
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
    try { (void)soa.span<int>(Lattice::typeName<Mass>()); } catch (const Lattice::ExceptionBase&) { wrongType = true; }
    try { (void)soa.span<float>("nope"); } catch (const Lattice::ExceptionBase& e) {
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
    for (int i = 1; i < 100; ++i)
        table.addRow(float(i), i);
    REQUIRE((soa.at<Mass>(0) == 1.008f && soa.at<Charge>(0) == 1), "data survives relayout");
    REQUIRE((soa.at<Charge>(99) == 99), "last row");
    soa.swapRows(0, 99);
    REQUIRE((soa.at<Charge>(0) == 99 && soa.at<Mass>(99) == 1.008f), "swap rows");
    rejects([&] { table.addRow(1.0f); });
}

TEST(StdData_namedSoAFindsRowsByName, Lattice::Fixture) {
    StdData::NamedSoA soa;
    soa.addCol<Mass>();
    const size_t h = soa.addRow("H", 1.008f);
    const size_t he = soa.addRow("He", 4.003f);
    REQUIRE((soa.requireRow("He") == he && soa.find("H") == h), "named rows");
    REQUIRE((soa.hasRow("H") && !soa.hasRow("Li")), "has row");
    rejects([&] { (void)soa.requireRow("Li"); });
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
}

int main() { return Lattice::Test::instance().runAll() == 0 ? 0 : 1; }
