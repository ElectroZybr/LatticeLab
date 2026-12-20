#include <lattice-test/Tests.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <vector>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/DLLoader.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <Lattice/kernel/StatusView.hpp>
#include <telemetry/Channel.hpp>
#include <units/Engine.hpp>
#include <units/Manager.hpp>

using namespace Lattice;

namespace {

bool near(double a, double b, double eps = 1e-6) { return std::abs(a - b) <= eps * std::max(1.0, std::abs(b)); }

Units::Engine buildStandardEngine() {
    Units::Engine engine;
    const std::vector<Units::PrefixRow> prefixes{
        {"f", "si", 1e-15, "femto", true, "-"},      {"p", "si", 1e-12, "pico", true, "-"},
        {"n", "si", 1e-9, "nano", true, "-"},        {"u", "si", 1e-6, "micro", true, "µ"},
        {"m", "si", 1e-3, "milli", true, "-"},       {"c", "si", 1e-2, "centi", false, "-"},
        {"k", "si", 1e3, "kilo", true, "-"},         {"M", "si", 1e6, "mega", true, "-"},
        {"G", "si", 1e9, "giga", true, "-"},         {"Ki", "iec", 1024.0, "kibi", true, "-"},
        {"Mi", "iec", 1048576.0, "mebi", true, "-"},
    };
    const std::vector<Units::UnitRow> units{
        {"m", "@L", 0.0, "meter", "si", "-"},
        {"kg", "@M", 0.0, "kilogram", "-", "-"},
        {"s", "@T", 0.0, "second", "si", "-"},
        {"A", "@I", 0.0, "ampere", "si", "-"},
        {"K", "@Theta", 0.0, "kelvin", "-", "-"},
        {"mol", "@N", 0.0, "mole", "si", "-"},
        {"cd", "@J", 0.0, "candela", "si", "-"},
        {"B", "@Data", 0.0, "byte", "iec,si", "-"},
        {"frame", "@Frame", 0.0, "frame", "-", "-"},
        {"px", "@Pixel", 0.0, "pixel", "-", "-"},
        {"g", "1e-3 kg", 0.0, "gram", "si", "-"},
        {"min", "60 s", 0.0, "minute", "-", "-"},
        {"h", "3600 s", 0.0, "hour", "-", "-"},
        {"Hz", "1 / s", 0.0, "hertz", "si", "-"},
        {"N", "kg * m / s^2", 0.0, "newton", "si", "-"},
        {"J", "N * m", 0.0, "joule", "si", "-"},
        {"W", "J / s", 0.0, "watt", "si", "-"},
        {"Pa", "N / m^2", 0.0, "pascal", "si", "-"},
        {"C", "K", 273.15, "celsius", "-", "°C"},
        {"in", "0.0254 m", 0.0, "inch", "-", "-"},
        {"ft", "12 in", 0.0, "foot", "-", "-"},
        {"mi", "5280 ft", 0.0, "mile", "-", "-"},
        {"lb", "0.45359237 kg", 0.0, "pound", "-", "-"},
        {"lbf", "4.4482216152605 N", 0.0, "pound-force", "-", "-"},
        {"psi", "lbf / in^2", 0.0, "pound per square inch", "-", "-"},
        {"mph", "mi / h", 0.0, "mile per hour", "-", "-"},
        {"F", "5 / 9 * K", 255.37222222222223, "fahrenheit", "-", "°F"},
        {"Ang", "1e-10 m", 0.0, "angstrom", "-", "Å"},
        {"eV", "1.602176634e-19 J", 0.0, "electronvolt", "si", "-"},
        {"fps", "frame / s", 0.0, "frames per second", "-", "-"},
        {"ratio", "1", 0.0, "ratio", "-", "1"},
        {"%", "0.01", 0.0, "percent", "-", "-"},
    };
    const auto warnings = engine.rebuild(prefixes, units);
    REQUIRE(warnings.empty());
    return engine;
}

struct Frames {
    int64_t drawn = 120;
    double length = 2.0;
    double mass = 1.0;
    double typo = 1.0;
};

} // namespace

TEST(Units_EngineAxesFormulasAndSystems, Lattice::Fixture,
     "Открытые оси (@Axis), семейства приставок, парсер формул, имперские/MD единицы, fps != Hz и предпочтения "
     "систем.") {
    auto engine = buildStandardEngine();

    const auto fs = engine.resolve("fs");
    const auto ms = engine.resolve("ms");
    const auto us = engine.resolve("µs");
    const auto m = engine.resolve("m");
    const auto ft = engine.resolve("ft");
    const auto ang = engine.resolve("Å");
    const auto c = engine.resolve("C");
    const auto f = engine.resolve("°F");
    const auto k = engine.resolve("K");
    const auto hz = engine.resolve("Hz");
    const auto fps = engine.resolve("fps");
    const auto frame = engine.resolve("frame");
    const auto px = engine.resolve("px");
    const auto s = engine.resolve("s");
    const auto j = engine.resolve("J");
    const auto w = engine.resolve("W");
    const auto psi = engine.resolve("psi");
    const auto pa = engine.resolve("Pa");
    const auto kib = engine.resolve("KiB");
    const auto mib = engine.resolve("MiB");
    const auto minU = engine.resolve("min");
    const auto ratio = engine.resolve("ratio");
    const auto percent = engine.resolve("%");

    REQUIRE(fs != Units::NoUnit && us != Units::NoUnit && ang != Units::NoUnit);
    REQUIRE(ratio != Units::NoUnit && percent != Units::NoUnit);
    REQUIRE(engine.unit(ratio)->quantity == "1");
    REQUIRE(engine.unit(percent)->quantity == "1");
    REQUIRE(engine.areCompatible(ratio, percent));
    REQUIRE(near(engine.convert(100.0, percent, ratio), 1.0));
    REQUIRE(near(engine.convert(0.25, ratio, percent), 25.0));
    REQUIRE(us == engine.resolve("us"));
    REQUIRE(ang == engine.resolve("Ang"));
    REQUIRE(near(engine.convert(1.0, ms, fs), 1e12));
    REQUIRE(near(engine.convert(1.0, ft, m), 0.3048));
    REQUIRE(near(engine.convert(100.0, c, f), 212.0));
    REQUIRE(near(engine.convert(300.0, k, c), 26.85));
    REQUIRE(near(engine.convert(1.0, psi, pa), 6894.757293168));
    REQUIRE(near(engine.convert(1024.0, kib, mib), 1.0));
    REQUIRE(near(engine.convert(2.0, minU, s), 120.0));

    REQUIRE(engine.areCompatible(minU, s));
    REQUIRE(engine.areCompatible(pa, engine.resolve("N/m^2")));
    REQUIRE(!engine.areCompatible(fps, hz));
    REQUIRE(!engine.areCompatible(frame, px));
    REQUIRE(!engine.areCompatible(engine.resolve("kJ/mol"), engine.resolve("eV")));

    REQUIRE(engine.resolve("C / s") == Units::NoUnit);
    REQUIRE(engine.resolve("F^2") == Units::NoUnit);

    REQUIRE(engine.divide(frame, s) == fps);
    REQUIRE(engine.divide(j, s) == w);
    const auto msPerFrame = engine.divide(ms, frame);
    REQUIRE(msPerFrame != Units::NoUnit);
    REQUIRE(engine.areCompatible(msPerFrame, engine.resolve("s/frame")));

    const std::map<Units::Dimension, Units::UnitId> imperialPrefs{
        {engine.unit(m)->dimension, ft},
        {engine.unit(k)->dimension, f},
        {engine.unit(s)->dimension, s},
    };
    REQUIRE(engine.preferredFor(m, imperialPrefs) == ft);
    REQUIRE(engine.preferredFor(ms, imperialPrefs) == ms);
    REQUIRE(engine.preferredFor(k, imperialPrefs) == f);

    const std::map<Units::Dimension, Units::UnitId> mdPrefs{
        {engine.unit(s)->dimension, fs},
    };
    REQUIRE(engine.preferredFor(ms, mdPrefs) == fs);
}

TEST(Units_LatticeSerializationAndTelemetry, Lattice::Fixture,
     "Интернирование .unit(\"...\") в ядре, таблицы через Serialization, неизвестные метки, /Units/system и rate=fps в "
     "Telemetry.") {
    const std::filesystem::path project = LAB_ROOT;
    DLLoader libraries;
    Context runtime;
    PackageManager packages{runtime.blueprints, libraries};
    for (const auto* name : {"stdio", "serialization", "units", "telemetry"})
        packages.scanDirectory(project / "packages" / name);
    packages.checkCandidates();
    REQUIRE(packages.loadCandidates() == 4);

    auto& nodes = runtime.nodes;
    const auto root = nodes.factory.folder(InvalidNodeId, "Root");
    const auto stdioNode = nodes.builder.add(root, runtime.blueprints.resolve("StdIo"), "");
    const auto serNode = nodes.builder.add(root, runtime.blueprints.resolve("Serialization"), "");
    const auto unitsNode = nodes.builder.add(root, runtime.blueprints.resolve("Units"), "");
    const auto telemetryNode = nodes.builder.add(root, runtime.blueprints.resolve("Telemetry"), "");
    const auto autosaveNode =
        nodes.registry.find("autosave", serNode, runtime.blueprints.resolve("Serialization::Autosave"));
    if (autosaveNode != InvalidNodeId) nodes.builder.del(serNode, autosaveNode);

    ExportId drawnExport = InvalidExportId;
    ExportId lengthExport = InvalidExportId;
    ExportId massExport = InvalidExportId;
    ExportId typoExport = InvalidExportId;
    {
        Lattice::NodeBuild parent{root, nodes};
        auto frames = parent.emplace<Frames>("Frames");
        drawnExport = frames.param("drawn", &Frames::drawn).unit("frame").id();
        lengthExport = frames.param("length", &Frames::length).unit("m").id();
        massExport = frames.param("mass", &Frames::mass).unit("kg").id();
        typoExport = frames.param("typo", &Frames::typo).unit("msec").id();
    }

    const auto invokeAction = [&](NodeId node, std::string_view name, std::vector<Value> args = {}) {
        ActionContext ctx{node};
        nodes.exports.invoke(nodes.exports.find(node, name), ctx, args);
        return std::vector<ActionOutput>(ctx.output().begin(), ctx.output().end());
    };

    invokeAction(serNode, "load");
    nodes.ops.maintain();

    const uint16_t lengthUnit = nodes.exports.unit(lengthExport);
    const uint16_t drawnUnit = nodes.exports.unit(drawnExport);
    const uint16_t massUnit = nodes.exports.unit(massExport);
    const uint16_t typoUnit = nodes.exports.unit(typoExport);
    REQUIRE(lengthUnit != 0u);
    REQUIRE(drawnUnit != 0u);
    REQUIRE(massUnit != 0u);
    REQUIRE(typoUnit != 0u);

    const auto describeUnit = [&](uint16_t id) {
        const auto out = invokeAction(unitsNode, "describe", {Value{static_cast<int64_t>(id)}});
        return std::get<Value>(out.front()).get<Object>();
    };

    const auto findEntry = [](const Array& list, std::string_view symbol) -> std::optional<Object> {
        for (const auto& item : list) {
            const auto obj = item.get<Object>();
            if (obj.at("symbol").get<std::string>() == symbol) return obj;
        }
        return std::nullopt;
    };

    // Unknown kernel unit symbol yields status detail and unknown=true badge.
    const auto unitsStatus = StatusView{nodes}.status(unitsNode);
    REQUIRE(unitsStatus && unitsStatus->detail.find("unknown unit 'msec'") != std::string::npos);
    const auto typoDesc = describeUnit(typoUnit);
    REQUIRE(typoDesc.at("symbol").get<std::string>() == "msec");
    REQUIRE(typoDesc.at("unknown").get<bool>());
    REQUIRE(typoDesc.at("units").get<Array>().empty());

    const auto revBefore = ExportsView{nodes}.value(nodes.exports.find(unitsNode, "revision"))->get<int64_t>();
    const auto descSi = describeUnit(lengthUnit);
    REQUIRE(descSi.at("symbol").get<std::string>() == "m");
    REQUIRE(descSi.at("displayBase").get<std::string>() == "m");
    REQUIRE(descSi.at("displayPrefix").get<std::string>().empty());
    const auto& lengthUnits = descSi.at("units").get<Array>();
    const auto& lengthPrefixes = descSi.at("prefixes").get<Array>();
    const auto meterEntry = findEntry(lengthUnits, "m");
    const auto footEntry = findEntry(lengthUnits, "ft");
    REQUIRE(meterEntry.has_value());
    REQUIRE(footEntry.has_value());
    REQUIRE(!meterEntry->at("families").get<Array>().empty());
    REQUIRE(footEntry->at("families").get<Array>().empty());
    REQUIRE(findEntry(lengthPrefixes, "c").has_value());
    REQUIRE(findEntry(lengthPrefixes, "d").has_value());

    // Prefix availability strictly follows the Prefixes column of the units table.
    const auto descFrame = describeUnit(drawnUnit);
    const auto& frameUnits = descFrame.at("units").get<Array>();
    REQUIRE(frameUnits.size() == 1);
    REQUIRE(frameUnits.front().get<Object>().at("families").get<Array>().empty());
    REQUIRE(descFrame.at("prefixes").get<Array>().empty());

    // kg collapses naturally to base g with prefix k.
    const auto descMass = describeUnit(massUnit);
    REQUIRE(descMass.at("displayBase").get<std::string>() == "g");
    REQUIRE(descMass.at("displayPrefix").get<std::string>() == "k");
    const auto& massUnits = descMass.at("units").get<Array>();
    REQUIRE(findEntry(massUnits, "g").has_value());
    REQUIRE(!findEntry(massUnits, "kg").has_value());

    const auto sysSelect = nodes.exports.find(unitsNode, "system");
    REQUIRE(sysSelect != InvalidExportId);
    const auto sysChoices = ExportsView{nodes}.rules(sysSelect).choices;
    REQUIRE(std::ranges::any_of(
        sysChoices, [](const Value& v) { return v.is<std::string>() && v.get<std::string>() == "imperial"; }));
    REQUIRE(nodes.exports.set(sysSelect, Value{"imperial"}));
    nodes.ops.maintain();

    const auto revAfter = ExportsView{nodes}.value(nodes.exports.find(unitsNode, "revision"))->get<int64_t>();
    REQUIRE(revAfter > revBefore);

    const auto descImp = describeUnit(lengthUnit);
    REQUIRE(descImp.at("displayBase").get<std::string>() == "ft");
    REQUIRE(descImp.at("displayPrefix").get<std::string>().empty());

    invokeAction(telemetryNode, "add", {Value{"drawn_rate"}, Value{"/Frames/drawn"}, Value{"periodic"}});
    nodes.ops.maintain();

    const auto chNode = nodes.registry.find("drawn_rate", telemetryNode, runtime.blueprints.id<Telemetry::Channel>());
    REQUIRE(chNode != InvalidNodeId);
    REQUIRE(nodes.exports.unitSymbol(nodes.exports.unit(nodes.exports.find(chNode, "period_ms"))) == "ms");
    REQUIRE(nodes.exports.unitSymbol(nodes.exports.unit(nodes.exports.find(chNode, "capacity"))) == "count");

    auto* channel =
        static_cast<Telemetry::Channel*>(nodes.query.resolve(chNode, nodes.blueprints.find<Telemetry::Channel>()));
    REQUIRE(channel != nullptr);
    REQUIRE(channel->yUnit() == drawnUnit);
    REQUIRE(channel->rateUnit() != 0u);
    REQUIRE(nodes.exports.unitSymbol(channel->rateUnit()) == "fps");

    nodes.ops.destroyBranch(root);
}
