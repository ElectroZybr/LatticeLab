#pragma once

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Units {

using AxisId = uint16_t;
using UnitId = uint16_t;

constexpr AxisId NoAxis = 0;
constexpr UnitId NoUnit = 0;

struct AxisPower {
    AxisId axis = NoAxis;
    int8_t exp = 0;
    friend constexpr bool operator==(AxisPower, AxisPower) noexcept = default;
    friend constexpr auto operator<=>(AxisPower, AxisPower) noexcept = default;
};

struct Dimension {
    std::vector<AxisPower> terms;

    bool isDimensionless() const noexcept { return terms.empty(); }
    friend bool operator==(const Dimension&, const Dimension&) noexcept = default;
    friend auto operator<=>(const Dimension&, const Dimension&) noexcept = default;

    friend Dimension operator*(const Dimension& a, const Dimension& b) { return combine(a, b, 1); }
    friend Dimension operator/(const Dimension& a, const Dimension& b) { return combine(a, b, -1); }
    Dimension pow(int8_t exp) const;

private:
    static Dimension combine(const Dimension& a, const Dimension& b, int8_t bSign);
};

struct PrefixRow {
    std::string symbol, family;
    double scale = 1.0;
    std::string name;
    bool autoScale = false;
    std::string display;
};

struct UnitRow {
    std::string symbol, def;
    double offset = 0.0;
    std::string name, prefixes, display;
};

struct UnitInfo {
    UnitId id = NoUnit;
    std::string symbol, display, name, quantity, baseSymbol;
    Dimension dimension;
    double scale = 1.0, offset = 0.0;
    bool autoScale = false, affine = false, registered = false;
    std::vector<std::string> prefixFamilies;

    double toBase(double v) const noexcept { return v * scale + offset; }
    double fromBase(double b) const noexcept { return (b - offset) / scale; }
    std::string_view shownSymbol() const noexcept { return display.empty() ? symbol : display; }
};

/// Open dimensional axes, prefix families, formula evaluation, and monotonic UnitIds.
class Engine {
public:
    std::vector<std::string> rebuild(std::span<const PrefixRow> prefixes, std::span<const UnitRow> units);
    UnitId resolve(std::string_view expr);
    UnitId find(std::string_view symbol) const;
    std::optional<UnitInfo> unit(UnitId id) const;
    bool areCompatible(UnitId a, UnitId b) const;
    double convert(double value, UnitId from, UnitId to) const;
    UnitId divide(UnitId y, UnitId x);
    std::vector<UnitId> compatible(UnitId id, UnitId preferred = NoUnit);
    std::vector<UnitId> compatibleBases(UnitId id) const;
    std::pair<UnitId, std::string> splitBasePrefix(UnitId id) const;
    std::span<const PrefixRow> prefixes() const noexcept { return prefixes_; }
    UnitId preferredFor(UnitId native, const std::map<Dimension, UnitId>& prefs) const;
    std::string formatDimension(const Dimension& dim) const;

private:
    friend struct Parser;

    std::optional<UnitInfo> lookupAtom(std::string_view token) const;
    UnitId intern(UnitInfo info, std::string_view key);
    bool tryDefineUnit(const UnitRow& row, std::string& error);
    void resolveUnits(std::span<const UnitRow> rows, std::vector<std::string>& warnings);

    std::vector<PrefixRow> prefixes_;
    std::vector<std::string> axisNames_;
    std::unordered_map<std::string, UnitId> keyToId_, symbolToId_, displayToId_;
    std::vector<std::optional<UnitInfo>> byId_;
    std::vector<UnitId> registeredIds_;
};

} // namespace Units
