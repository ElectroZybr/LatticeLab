#include "Manager.hpp"

#include <algorithm>
#include <format>
#include <unordered_set>

#include <lattice-tools/Exception.hpp>

namespace Units {
namespace {
using Error = Lattice::Exception<Manager>;

std::string clean(std::string s) { return s == "-" ? std::string{} : s; }

} // namespace

template<typename T>
void ObservedTable::addColumn(std::string name) {
    columns_.push_back({std::move(name), Lattice::tableType<T>(), std::vector<T>(rows_)});
}
template void ObservedTable::addColumn<std::string>(std::string);
template void ObservedTable::addColumn<double>(std::string);
template void ObservedTable::addColumn<int64_t>(std::string);

template<typename T>
const std::vector<T>& ObservedTable::columnValues(size_t col) const {
    return *std::get_if<std::vector<T>>(&columns_.at(col).data);
}
template const std::vector<std::string>& ObservedTable::columnValues<std::string>(size_t) const;
template const std::vector<double>& ObservedTable::columnValues<double>(size_t) const;
template const std::vector<int64_t>& ObservedTable::columnValues<int64_t>(size_t) const;

Lattice::ColumnView ObservedTable::column(size_t index) const {
    const auto& col = columns_.at(index);
    const void* ptr = std::visit([](const auto& v) -> const void* { return v.data(); }, col.data);
    return {col.name, col.type, ptr, rows_, col.type.size};
}

void ObservedTable::resize(size_t rows) {
    for (auto& col : columns_) std::visit([rows](auto& v) { v.resize(rows); }, col.data);
    rows_ = rows;
    ++version_;
}

void* ObservedTable::mutableElement(size_t column, size_t row) {
    if (column >= columns_.size() || row >= rows_) throw Error("Cell ({}, {}) out of range", column, row);
    return std::visit([row](auto& v) -> void* { return &v[row]; }, columns_[column].data);
}

const std::vector<DisplaySystem::Entry>& DisplaySystem::fields() {
    static const std::vector<Entry> list{
        {"length", &DisplaySystem::length},     {"time", &DisplaySystem::time},
        {"mass", &DisplaySystem::mass},         {"temperature", &DisplaySystem::temperature},
        {"energy", &DisplaySystem::energy},     {"force", &DisplaySystem::force},
        {"pressure", &DisplaySystem::pressure}, {"velocity", &DisplaySystem::velocity},
        {"power", &DisplaySystem::power},       {"frequency", &DisplaySystem::frequency},
        {"angle", &DisplaySystem::angle},       {"data", &DisplaySystem::data},
    };
    return list;
}

Lattice::ParamResult DisplaySystem::assign(std::string DisplaySystem::* field, const std::string& value) {
    if (value.empty()) return Lattice::reject(Lattice::ParamError::Length, "unit expression must not be empty");
    if (this->*field != value) {
        this->*field = value;
        ++version;
    }
    return {};
}

Manager::~Manager() { detach(); }

void Manager::attach(Lattice::NodeSystem& nodes, Lattice::NodeId owner) {
    detach();
    nodes_ = &nodes;
    owner_ = owner;
    buildObserver_ = nodes.ops.observeBuilds([this] { syncIfStale(); });
    status.set(Lattice::Status::State::Ready);
}

void Manager::detach() {
    if (!nodes_) return;
    if (buildObserver_ != 0) nodes_->ops.unobserveBuilds(buildObserver_);
    buildObserver_ = 0;
    nodes_ = nullptr;
    owner_ = Lattice::InvalidNodeId;
}

uint64_t Manager::combinedVersion() const noexcept {
    uint64_t v = system_ ? system_->version * 17u : 1u;
    if (prefixes_) v = v * 33u + prefixes_->version();
    if (units_) v = v * 33u + units_->version();
    return v;
}

void Manager::syncIfStale() {
    if (combinedVersion() != lastVersion_ || (nodes_ && nodes_->exports.unitCount() != lastUnitCount_)) sync();
}

void Manager::sync() {
    std::vector<PrefixRow> pRows;
    if (prefixes_) {
        const auto& sym = prefixes_->columnValues<std::string>(0);
        const auto& fam = prefixes_->columnValues<std::string>(1);
        const auto& scl = prefixes_->columnValues<double>(2);
        const auto& nam = prefixes_->columnValues<std::string>(3);
        const auto& aut = prefixes_->columnValues<int64_t>(4);
        const auto& dsp = prefixes_->columnValues<std::string>(5);
        for (size_t r = 0; r < prefixes_->rows(); ++r)
            pRows.push_back({clean(sym[r]), clean(fam[r]), scl[r], clean(nam[r]), aut[r] != 0, clean(dsp[r])});
    }
    std::vector<UnitRow> uRows;
    if (units_) {
        const auto& sym = units_->columnValues<std::string>(0);
        const auto& def = units_->columnValues<std::string>(1);
        const auto& off = units_->columnValues<double>(2);
        const auto& nam = units_->columnValues<std::string>(3);
        const auto& pfx = units_->columnValues<std::string>(4);
        const auto& dsp = units_->columnValues<std::string>(5);
        for (size_t r = 0; r < units_->rows(); ++r)
            uRows.push_back({clean(sym[r]), clean(def[r]), off[r], clean(nam[r]), clean(pfx[r]), clean(dsp[r])});
    }
    auto warnings = engine_.rebuild(pRows, uRows);

    systemPrefs_.clear();
    if (system_) {
        for (const auto& entry : DisplaySystem::fields()) {
            const auto& expr = system_->*(entry.field);
            if (const auto info = engine_.unit(engine_.resolve(expr)))
                systemPrefs_[info->dimension] = info->id;
            else if (!expr.empty())
                warnings.push_back(std::format("system.{}: unknown '{}'", entry.name, expr));
        }
    }

    if (nodes_) {
        const uint16_t count = nodes_->exports.unitCount();
        for (uint16_t kid = 1; kid <= count; ++kid) {
            const std::string_view sym = nodes_->exports.unitSymbol(kid);
            if (!sym.empty() && engine_.resolve(sym) == NoUnit)
                warnings.push_back(std::format("unknown unit '{}'", sym));
        }
        lastUnitCount_ = count;
    }

    lastVersion_ = combinedVersion();
    ++revision_;
    if (warnings.empty())
        status.set(Lattice::Status::State::Ready);
    else
        status.set(Lattice::Status::State::Ready,
                   warnings.size() == 1 ? warnings[0] : std::format("{} ({} warnings)", warnings[0], warnings.size()));
}

std::optional<Lattice::Object> Manager::describe(int64_t kernelUnitId) {
    syncIfStale();
    if (!nodes_ || kernelUnitId <= 0 || kernelUnitId > UINT16_MAX) return std::nullopt;
    const std::string_view sym = nodes_->exports.unitSymbol(static_cast<uint16_t>(kernelUnitId));
    if (sym.empty()) return std::nullopt;

    const auto info = engine_.unit(engine_.resolve(sym));
    if (!info) {
        return Lattice::Object{{"id", Lattice::Value{kernelUnitId}},
                               {"symbol", Lattice::Value{std::string(sym)}},
                               {"name", Lattice::Value{std::string("unknown unit")}},
                               {"quantity", Lattice::Value{std::string{}}},
                               {"scale", Lattice::Value{1.0}},
                               {"offset", Lattice::Value{0.0}},
                               {"displayBase", Lattice::Value{std::string(sym)}},
                               {"displayPrefix", Lattice::Value{std::string{}}},
                               {"unknown", Lattice::Value{true}},
                               {"units", Lattice::Value{Lattice::Array{}}},
                               {"prefixes", Lattice::Value{Lattice::Array{}}}};
    }
    const UnitId displayId = engine_.preferredFor(info->id, systemPrefs_);
    const auto [dispBaseId, dispPrefix] = engine_.splitBasePrefix(displayId);
    const auto dispBase = engine_.unit(dispBaseId);

    std::unordered_set<std::string> usedFamilies;
    Lattice::Array unitsArr;
    for (const UnitId baseId : engine_.compatibleBases(info->id)) {
        const auto base = engine_.unit(baseId);
        if (!base) continue;
        Lattice::Array families;
        if (!base->affine) {
            for (const auto& f : base->prefixFamilies) {
                families.push_back(Lattice::Value{f});
                usedFamilies.insert(f);
            }
        }
        unitsArr.push_back(Lattice::Value{Lattice::Object{
            {"id", Lattice::Value{int64_t(base->id)}},
            {"symbol", Lattice::Value{base->symbol}},
            {"display", Lattice::Value{std::string(base->shownSymbol())}},
            {"name", Lattice::Value{base->name}},
            {"scale", Lattice::Value{base->scale}},
            {"offset", Lattice::Value{base->offset}},
            {"affine", Lattice::Value{base->affine}},
            {"families", Lattice::Value{std::move(families)}},
        }});
    }

    Lattice::Array prefixesArr;
    for (const PrefixRow& p : engine_.prefixes()) {
        if (!usedFamilies.contains(p.family)) continue;
        prefixesArr.push_back(Lattice::Value{Lattice::Object{
            {"symbol", Lattice::Value{p.symbol}},
            {"display", Lattice::Value{p.display}},
            {"name", Lattice::Value{p.name}},
            {"scale", Lattice::Value{p.scale}},
            {"family", Lattice::Value{p.family}},
        }});
    }

    return Lattice::Object{
        {"id", Lattice::Value{int64_t(info->id)}},
        {"symbol", Lattice::Value{std::string(info->shownSymbol())}},
        {"name", Lattice::Value{info->name}},
        {"quantity", Lattice::Value{info->quantity}},
        {"scale", Lattice::Value{info->scale}},
        {"offset", Lattice::Value{info->offset}},
        {"displayBase", Lattice::Value{dispBase ? dispBase->symbol : info->symbol}},
        {"displayPrefix", Lattice::Value{dispPrefix}},
        {"units", Lattice::Value{std::move(unitsArr)}},
        {"prefixes", Lattice::Value{std::move(prefixesArr)}},
    };
}

int64_t Manager::resolve(const std::string& expr) {
    syncIfStale();
    const UnitId id = engine_.resolve(expr);
    if (id == NoUnit) return 0;
    const auto info = engine_.unit(id);
    if (!nodes_ || !info) return static_cast<int64_t>(id);
    return static_cast<int64_t>(nodes_->exports.internUnit(info->symbol));
}

int64_t Manager::divide(int64_t numKernelId, int64_t denKernelId) {
    syncIfStale();
    if (!nodes_ || numKernelId <= 0 || denKernelId <= 0 || numKernelId > UINT16_MAX || denKernelId > UINT16_MAX)
        return 0;
    const UnitId ny = engine_.resolve(nodes_->exports.unitSymbol(static_cast<uint16_t>(numKernelId)));
    const UnitId nx = engine_.resolve(nodes_->exports.unitSymbol(static_cast<uint16_t>(denKernelId)));
    const UnitId res = engine_.divide(ny, nx);
    const auto info = engine_.unit(res);
    return info ? static_cast<int64_t>(nodes_->exports.internUnit(info->symbol)) : 0;
}

double Manager::convert(double value, const std::string& from, const std::string& to) {
    syncIfStale();
    const UnitId f = engine_.resolve(from), t = engine_.resolve(to);
    if (f == NoUnit || t == NoUnit) throw Error("Unknown unit '{}'", f == NoUnit ? from : to);
    return engine_.convert(value, f, t);
}

} // namespace Units
