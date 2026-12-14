#include "Engine.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <unordered_set>

#include <lattice-tools/Charconv.hpp>
#include <lattice-tools/Exception.hpp>

namespace Units {
namespace {
using Error = Lattice::Exception<Engine>;

bool sameScale(double a, double b) noexcept {
    return std::abs(a - b) <= 1e-12 * std::max(1.0, std::max(std::abs(a), std::abs(b)));
}

std::string_view trim(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return sv;
}

std::vector<std::string> splitCsv(std::string_view text) {
    std::vector<std::string> out;
    for (size_t pos = 0; pos < text.size();) {
        const size_t comma = text.find(',', pos);
        const auto part = trim(comma == std::string_view::npos ? text.substr(pos) : text.substr(pos, comma - pos));
        if (!part.empty() && part != "-") out.emplace_back(part);
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    return out;
}

std::string normalizeExpr(std::string_view expr) {
    std::string out;
    bool spacePending = false;
    for (unsigned char ch : expr) {
        if (std::isspace(ch)) {
            spacePending = !out.empty();
            continue;
        }
        const bool op = (ch == '*' || ch == '/' || ch == '^' || ch == '(' || ch == ')');
        if (spacePending && !op && out.back() != '*' && out.back() != '/' && out.back() != '^' && out.back() != '(')
            out.push_back('*');
        spacePending = false;
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

bool isIdentStart(unsigned char ch) noexcept { return std::isalpha(ch) || ch == '_' || ch == '%' || ch >= 0x80; }
bool isIdentChar(unsigned char ch) noexcept { return std::isalnum(ch) || ch == '_' || ch == '%' || ch >= 0x80; }

} // namespace

Dimension Dimension::pow(int8_t exp) const {
    if (exp == 0 || terms.empty()) return {};
    Dimension out;
    for (const AxisPower& t : terms)
        if (const int8_t e = static_cast<int8_t>(t.exp * exp); e != 0) out.terms.push_back({t.axis, e});
    return out;
}

Dimension Dimension::combine(const Dimension& a, const Dimension& b, int8_t bSign) {
    Dimension out;
    size_t i = 0, j = 0;
    while (i < a.terms.size() || j < b.terms.size()) {
        const AxisId axA = i < a.terms.size() ? a.terms[i].axis : UINT16_MAX;
        const AxisId axB = j < b.terms.size() ? b.terms[j].axis : UINT16_MAX;
        const AxisId ax = std::min(axA, axB);
        const int e = (axA == ax ? a.terms[i++].exp : 0) + (axB == ax ? b.terms[j++].exp * bSign : 0);
        if (e != 0) out.terms.push_back({ax, static_cast<int8_t>(e)});
    }
    return out;
}

struct Parser {
    const Engine& engine;
    std::string_view in;
    size_t pos = 0;
    std::string err;

    struct Val {
        Dimension dim;
        double scale = 1.0;
        std::optional<UnitInfo> atom;
        bool compound = false;
    };

    void skip() {
        while (pos < in.size() && std::isspace(static_cast<unsigned char>(in[pos]))) ++pos;
    }

    std::optional<Val> parse() {
        skip();
        auto v = expr();
        skip();
        if (!v || !err.empty() || pos != in.size() || !std::isfinite(v->scale) || v->scale <= 0.0) {
            if (err.empty())
                err = pos != in.size() ? std::format("unexpected '{}'", in.substr(pos)) : "invalid formula";
            return std::nullopt;
        }
        return v;
    }

    std::optional<Val> expr() {
        auto lhs = term();
        while (lhs && err.empty()) {
            skip();
            if (pos >= in.size() || in[pos] == ')') break;
            const bool div = in[pos] == '/';
            const bool hasOp = div || in[pos] == '*';
            if (!hasOp && !isIdentStart(static_cast<unsigned char>(in[pos])) &&
                !std::isdigit(static_cast<unsigned char>(in[pos])) && in[pos] != '.' && in[pos] != '(')
                break;
            if (hasOp) ++pos;
            auto rhs = term();
            if (!rhs) return std::nullopt;
            if ((lhs->atom && lhs->atom->affine) || (rhs->atom && rhs->atom->affine)) {
                err = "affine unit cannot appear inside compound expression";
                return std::nullopt;
            }
            lhs = {div ? (lhs->dim / rhs->dim) : (lhs->dim * rhs->dim),
                   div ? (lhs->scale / rhs->scale) : (lhs->scale * rhs->scale), std::nullopt, true};
        }
        return lhs;
    }

    std::optional<Val> term() {
        auto base = atom();
        if (!base) return std::nullopt;
        skip();
        if (pos >= in.size() || in[pos] != '^') return base;
        ++pos;
        skip();
        const size_t start = pos;
        if (pos < in.size() && (in[pos] == '-' || in[pos] == '+')) ++pos;
        while (pos < in.size() && std::isdigit(static_cast<unsigned char>(in[pos]))) ++pos;
        int exp = 0;
        const auto [ptr, ec] = std::from_chars(in.data() + start, in.data() + pos, exp);
        if (ec != std::errc{} || ptr != in.data() + pos || exp < -64 || exp > 64) {
            err = "invalid exponent";
            return std::nullopt;
        }
        if (base->atom && base->atom->affine && exp != 1) {
            err = "affine unit cannot be raised to a power";
            return std::nullopt;
        }
        return Val{base->dim.pow(static_cast<int8_t>(exp)), std::pow(base->scale, exp), std::nullopt, true};
    }

    std::optional<Val> atom() {
        skip();
        if (pos >= in.size()) {
            err = "unexpected end of formula";
            return std::nullopt;
        }
        const unsigned char ch = static_cast<unsigned char>(in[pos]);
        if (ch == '(') {
            ++pos;
            auto inner = expr();
            skip();
            if (!inner || pos >= in.size() || in[pos++] != ')') {
                err = "missing ')'";
                return std::nullopt;
            }
            inner->compound = true;
            return inner;
        }
        if (std::isdigit(ch) || ch == '.') {
            double val = 0.0;
            const auto [ptr, ec] = Lattice::fromChars(in.data() + pos, in.data() + in.size(), val);
            if (ec != std::errc{} || ptr == in.data() + pos || !std::isfinite(val) || val <= 0.0) {
                err = "invalid numeric factor";
                return std::nullopt;
            }
            pos = static_cast<size_t>(ptr - in.data());
            return Val{{}, val, std::nullopt, true};
        }
        if (!isIdentStart(ch)) {
            err = std::format("unexpected '{}'", in[pos]);
            return std::nullopt;
        }
        const size_t start = pos;
        while (pos < in.size() && isIdentChar(static_cast<unsigned char>(in[pos]))) ++pos;
        const std::string_view tok = in.substr(start, pos - start);
        const auto found = engine.lookupAtom(tok);
        if (!found) {
            err = std::format("unknown unit '{}'", tok);
            return std::nullopt;
        }
        return Val{found->dimension, found->scale, *found, false};
    }
};

std::vector<std::string> Engine::rebuild(std::span<const PrefixRow> prefixes, std::span<const UnitRow> units) {
    std::vector<std::string> warnings;
    prefixes_.clear();
    axisNames_.clear();
    symbolToId_.clear();
    displayToId_.clear();
    registeredIds_.clear();
    for (auto& slot : byId_) slot.reset();

    for (const auto& row : prefixes) {
        if (row.symbol.empty() || row.family.empty() || !std::isfinite(row.scale) || row.scale <= 0.0) {
            warnings.push_back(std::format("invalid prefix '{}'", row.symbol));
            continue;
        }
        PrefixRow normalized = row;
        if (normalized.display.empty() || normalized.display == "-") normalized.display = normalized.symbol;
        prefixes_.push_back(std::move(normalized));
    }

    std::vector<UnitRow> derived;
    for (const auto& row : units) {
        if (!row.def.starts_with('@')) {
            derived.push_back(row);
            continue;
        }
        const std::string axis = row.def.substr(1);
        if (row.symbol.empty() || axis.empty()) {
            warnings.push_back(std::format("invalid axis '{}'", row.symbol));
            continue;
        }
        axisNames_.push_back(axis);
        const AxisId id = static_cast<AxisId>(axisNames_.size());
        const std::string disp = (row.display.empty() || row.display == "-") ? row.symbol : row.display;
        registeredIds_.push_back(intern({NoUnit,
                                         row.symbol,
                                         disp,
                                         row.name,
                                         {},
                                         row.symbol,
                                         {.terms = {{id, 1}}},
                                         1.0,
                                         0.0,
                                         false,
                                         false,
                                         true,
                                         splitCsv(row.prefixes)},
                                        row.symbol));
    }
    resolveUnits(derived, warnings);

    std::vector<std::string> stale;
    for (const auto& [key, id] : keyToId_)
        if (id != NoUnit && id <= byId_.size() && !byId_[id - 1]) stale.push_back(key);
    for (const auto& key : stale) resolve(key);
    return warnings;
}

void Engine::resolveUnits(std::span<const UnitRow> rows, std::vector<std::string>& warnings) {
    std::vector<size_t> pending(rows.size());
    for (size_t i = 0; i < rows.size(); ++i) pending[i] = i;
    std::vector<std::string> errs(rows.size());
    while (!pending.empty()) {
        std::vector<size_t> next;
        for (const size_t idx : pending)
            if (!tryDefineUnit(rows[idx], errs[idx])) next.push_back(idx);
        if (next.size() == pending.size()) {
            for (const size_t idx : next) warnings.push_back(std::format("unit '{}': {}", rows[idx].symbol, errs[idx]));
            break;
        }
        pending = std::move(next);
    }
}

bool Engine::tryDefineUnit(const UnitRow& row, std::string& error) {
    if (row.symbol.empty() || row.def.empty() || !std::isfinite(row.offset)) {
        error = "invalid symbol, definition, or offset";
        return false;
    }
    if (symbolToId_.contains(row.symbol)) {
        error = "duplicate symbol";
        return false;
    }
    Parser p{*this, row.def};
    const auto val = p.parse();
    if (!val) {
        error = p.err;
        return false;
    }
    const std::string disp = (row.display.empty() || row.display == "-") ? row.symbol : row.display;
    registeredIds_.push_back(intern({NoUnit,
                                     row.symbol,
                                     disp,
                                     row.name,
                                     {},
                                     row.symbol,
                                     val->dim,
                                     val->scale,
                                     row.offset,
                                     false,
                                     row.offset != 0.0,
                                     true,
                                     splitCsv(row.prefixes)},
                                    row.symbol));
    return true;
}

UnitId Engine::intern(UnitInfo info, std::string_view key) {
    if (!keyToId_.contains(std::string(key)) && byId_.size() >= UINT16_MAX) throw Error("Too many interned units");
    auto [it, inserted] = keyToId_.emplace(std::string(key), static_cast<UnitId>(byId_.size() + 1));
    const UnitId id = it->second;
    if (inserted) byId_.resize(id);
    info.id = id;
    if (info.quantity.empty()) info.quantity = formatDimension(info.dimension);
    symbolToId_[info.symbol] = id;
    if (!info.display.empty()) displayToId_[info.display] = id;
    byId_[id - 1] = std::move(info);
    return id;
}

std::optional<UnitInfo> Engine::lookupAtom(std::string_view token) const {
    if (const UnitId exact = find(token); exact != NoUnit) return unit(exact);
    const PrefixRow* bestP = nullptr;
    const UnitInfo* bestB = nullptr;
    size_t bestLen = 0;
    for (const PrefixRow& p : prefixes_) {
        for (const std::string_view pt : {std::string_view{p.symbol}, std::string_view{p.display}}) {
            if (pt.empty() || token.size() <= pt.size() || !token.starts_with(pt) || pt.size() < bestLen) continue;
            const UnitId bid = find(token.substr(pt.size()));
            if (bid == NoUnit) continue;
            const auto& base = byId_[bid - 1];
            if (!base || !base->registered || !std::ranges::contains(base->prefixFamilies, p.family)) continue;
            bestP = &p;
            bestB = &*base;
            bestLen = pt.size();
        }
    }
    if (!bestP || !bestB) return std::nullopt;
    const std::string sym = bestP->symbol + bestB->symbol;
    return UnitInfo{NoUnit,
                    sym,
                    bestP->display + bestB->display,
                    bestP->name.empty() ? sym : bestP->name + bestB->name,
                    {},
                    bestB->symbol,
                    bestB->dimension,
                    bestP->scale * bestB->scale,
                    0.0,
                    bestP->autoScale,
                    false,
                    false,
                    {}};
}

UnitId Engine::find(std::string_view symbol) const {
    const std::string key(symbol);
    if (const auto it = symbolToId_.find(key); it != symbolToId_.end()) return it->second;
    if (const auto it = displayToId_.find(key); it != displayToId_.end()) return it->second;
    return NoUnit;
}

UnitId Engine::resolve(std::string_view expr) {
    const auto trimmed = trim(expr);
    if (trimmed.empty()) return NoUnit;
    if (const UnitId exact = find(trimmed); exact != NoUnit) return exact;
    Parser p{*this, trimmed};
    const auto val = p.parse();
    if (!val) return NoUnit;
    if (!val->compound && val->atom) {
        if (const UnitId existing = find(val->atom->symbol); existing != NoUnit) return existing;
        const std::string key = val->atom->symbol;
        return intern(*val->atom, key);
    }
    const std::string norm = normalizeExpr(trimmed);
    if (const UnitId existing = find(norm); existing != NoUnit) return existing;
    return intern({NoUnit, norm, norm, norm, {}, norm, val->dim, val->scale}, norm);
}

std::optional<UnitInfo> Engine::unit(UnitId id) const {
    return (id == NoUnit || id > byId_.size()) ? std::nullopt : byId_[id - 1];
}

bool Engine::areCompatible(UnitId a, UnitId b) const {
    const auto ua = unit(a), ub = unit(b);
    return ua && ub && ua->dimension == ub->dimension;
}

double Engine::convert(double value, UnitId from, UnitId to) const {
    if (from == to) return value;
    const auto ua = unit(from), ub = unit(to);
    if (!ua || !ub) throw Error("Unknown unit #{}", !ua ? from : to);
    if (ua->dimension != ub->dimension)
        throw Error("Cannot convert '{}' to '{}': incompatible dimensions", ua->symbol, ub->symbol);
    return ub->fromBase(ua->toBase(value));
}

UnitId Engine::divide(UnitId y, UnitId x) {
    const auto uy = unit(y), ux = unit(x);
    if (!uy || !ux || uy->affine || ux->affine) return NoUnit;
    const Dimension dim = uy->dimension / ux->dimension;
    const double scale = uy->scale / ux->scale;
    if (dim.isDimensionless() && sameScale(scale, 1.0)) return NoUnit;
    for (const UnitId id : registeredIds_) {
        const auto& u = byId_[id - 1];
        if (u && !u->affine && u->dimension == dim && sameScale(u->scale, scale)) return id;
    }
    const auto wrap = [](std::string_view s) {
        return s.find_first_of("*/") != std::string_view::npos ? "(" + std::string(s) + ")" : std::string(s);
    };
    return resolve(wrap(uy->symbol) + "/" + wrap(ux->symbol));
}

std::vector<UnitId> Engine::compatible(UnitId id, UnitId preferred) {
    const auto target = unit(id);
    if (!target) return {};
    std::vector<UnitId> cands{id};
    if (preferred != NoUnit && areCompatible(id, preferred)) cands.push_back(preferred);
    for (const UnitId rid : registeredIds_) {
        const auto reg = unit(rid);
        if (!reg || reg->dimension != target->dimension) continue;
        cands.push_back(rid);
        for (const PrefixRow& p : prefixes_)
            if (p.autoScale && std::ranges::contains(reg->prefixFamilies, p.family))
                cands.push_back(resolve(p.symbol + reg->symbol));
    }
    std::unordered_set<UnitId> seen;
    std::vector<UnitId> out;
    for (const UnitId cid : cands)
        if (cid != NoUnit && seen.insert(cid).second) out.push_back(cid);
    std::ranges::sort(out, [&](UnitId a, UnitId b) {
        const auto ua = *unit(a), ub = *unit(b);
        if (ua.affine != ub.affine) return !ua.affine;
        return !sameScale(ua.scale, ub.scale) ? ua.scale < ub.scale : ua.symbol < ub.symbol;
    });
    return out;
}

std::pair<UnitId, std::string> Engine::splitBasePrefix(UnitId id) const {
    const auto u = unit(id);
    if (!u) return {NoUnit, {}};
    if (!u->baseSymbol.empty() && u->baseSymbol != u->symbol && u->symbol.ends_with(u->baseSymbol)) {
        if (const UnitId bid = find(u->baseSymbol); bid != NoUnit)
            return {bid, u->symbol.substr(0, u->symbol.size() - u->baseSymbol.size())};
    }
    if (!u->affine) {
        for (const UnitId oid : registeredIds_) {
            if (oid == u->id) continue;
            const auto other = unit(oid);
            if (!other || other->affine || other->dimension != u->dimension) continue;
            for (const PrefixRow& p : prefixes_) {
                if (u->symbol.size() == p.symbol.size() + other->symbol.size() && u->symbol.starts_with(p.symbol) &&
                    u->symbol.ends_with(other->symbol) && sameScale(p.scale * other->scale, u->scale))
                    return {other->id, p.symbol};
            }
        }
    }
    return {u->id, {}};
}

std::vector<UnitId> Engine::compatibleBases(UnitId id) const {
    const auto target = unit(id);
    if (!target) return {};
    std::unordered_set<UnitId> seen;
    std::vector<UnitId> out;
    for (const UnitId rid : registeredIds_) {
        const auto reg = unit(rid);
        if (!reg || reg->dimension != target->dimension) continue;
        const UnitId baseId = splitBasePrefix(rid).first;
        if (baseId != NoUnit && seen.insert(baseId).second) out.push_back(baseId);
    }
    if (out.empty()) {
        const UnitId fallback = splitBasePrefix(id).first;
        if (fallback != NoUnit) out.push_back(fallback);
    }
    std::ranges::sort(out, [&](UnitId a, UnitId b) {
        const auto ua = *unit(a), ub = *unit(b);
        if (ua.affine != ub.affine) return !ua.affine;
        return !sameScale(ua.scale, ub.scale) ? ua.scale < ub.scale : ua.symbol < ub.symbol;
    });
    return out;
}

UnitId Engine::preferredFor(UnitId native, const std::map<Dimension, UnitId>& prefs) const {
    const auto info = unit(native);
    if (!info) return native;
    const auto it = prefs.find(info->dimension);
    const auto pref = (it != prefs.end()) ? unit(it->second) : std::nullopt;
    if (!pref) return native;
    return (info->baseSymbol == pref->symbol && pref->baseSymbol == pref->symbol) ? native : pref->id;
}

std::string Engine::formatDimension(const Dimension& dim) const {
    if (dim.isDimensionless()) return "1";
    auto part = [&](bool pos) {
        std::string s;
        for (const AxisPower& t : dim.terms) {
            if ((t.exp > 0) != pos) continue;
            if (!s.empty()) s += " * ";
            s += (t.axis > 0 && t.axis <= axisNames_.size()) ? axisNames_[t.axis - 1] : std::format("A{}", t.axis);
            if (std::abs(t.exp) > 1) s += "^" + std::to_string(std::abs(t.exp));
        }
        return s;
    };
    const std::string num = part(true), den = part(false);
    return den.empty() ? num : (num.empty() ? "1 / " + den : num + " / " + den);
}

} // namespace Units
