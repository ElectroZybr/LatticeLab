#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <lattice-tools/Exception.hpp>

namespace Compute {

class Compiled;

struct PlacementRule {
    std::string stage;
    std::string parts;
    std::string device;
    std::string program = "*";

    bool operator==(const PlacementRule&) const = default;
};

struct PartRange {
    bool all = false;
    size_t begin = 0;
    size_t end = 0;

    bool matches(size_t part) const noexcept { return all || (part >= begin && part <= end); }
};

namespace detail {
inline std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}
inline std::optional<size_t> parseUint(std::string_view s) noexcept {
    s = trim(s);
    size_t v = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    return (ec == std::errc{} && ptr == s.data() + s.size() && !s.empty()) ? std::optional(v) : std::nullopt;
}
} // namespace detail

inline std::optional<PartRange> parsePartRange(std::string_view spec) noexcept {
    spec = detail::trim(spec);
    if (spec.empty()) return std::nullopt;
    if (spec == "*") return PartRange{.all = true};
    if (const auto dots = spec.find(".."); dots != std::string_view::npos) {
        const auto a = detail::parseUint(spec.substr(0, dots));
        const auto b = detail::parseUint(spec.substr(dots + 2));
        if (!a || !b || *a > *b) return std::nullopt;
        return PartRange{.begin = *a, .end = *b};
    }
    const auto single = detail::parseUint(spec);
    return single ? std::optional(PartRange{.begin = *single, .end = *single}) : std::nullopt;
}

inline std::string resolvePlacement(std::span<const PlacementRule> rules, std::string_view stage, size_t part,
                                    std::string_view fallback = "cpu0", std::string_view program = "*") {
    std::string out{fallback};
    for (const auto& r : rules) {
        const auto prog = detail::trim(r.program);
        const auto st = detail::trim(r.stage);
        const auto dev = detail::trim(r.device);
        if (st.empty() || dev.empty()) continue;
        if (!prog.empty() && prog != "*" && prog != program) continue;
        if (st != "*" && st != stage) continue;
        const auto range = parsePartRange(r.parts);
        if (range && range->matches(part)) out.assign(dev);
    }
    return out;
}

inline std::vector<uint32_t> activeParts(std::span<const PlacementRule> rules, std::span<const std::string> stages,
                                         size_t slots, std::string_view program = "*") {
    if (slots == 0) return {};
    std::vector<uint32_t> result{0u};
    auto sig = [&](size_t part) {
        std::vector<std::string> s;
        s.reserve(stages.size());
        for (const auto& st : stages) s.push_back(resolvePlacement(rules, st, part, "cpu0", program));
        return s;
    };
    const auto base = sig(0);
    for (size_t p = 1; p < slots; ++p)
        if (sig(p) != base) result.push_back(uint32_t(p));
    return result;
}

/// Однопоточная таблица правил размещения `(program, stage, parts, device)` у владельца `Compute::Runtime`.
class PlacementTable final {
    using Error = Lattice::Exception<PlacementTable>;

public:
    explicit PlacementTable(std::vector<std::string> allowed = {},
                            std::vector<PlacementRule> initial = {{"*", "*", "cpu0"}})
        : allowed_(std::move(allowed)) {
        replaceRules(std::move(initial));
    }

    uint64_t stamp() const noexcept { return stamp_; }
    size_t size() const noexcept { return rules_.size(); }
    const std::vector<PlacementRule>& rules() const noexcept { return rules_; }

    void setAllowedDevices(std::vector<std::string> allowed) { allowed_ = std::move(allowed); }

    void ensureDefaultRule(std::string_view device) {
        if (device.empty() || !rules_.empty()) return;
        rules_.push_back({"*", "*", std::string(device), "*"});
        ++stamp_;
    }

    bool replaceRules(std::vector<PlacementRule> next) {
        normalizeAndValidate(next);
        if (next == rules_) return false;
        rules_ = std::move(next);
        ++stamp_;
        return true;
    }

    bool replaceProgramRules(std::string_view program, std::vector<PlacementRule> next) {
        const std::string prog{detail::trim(program)};
        if (prog.empty()) throw Error("Placement program must not be empty");
        for (auto& r : next) {
            if (detail::trim(r.program).empty() || r.program == "*") r.program = prog;
        }
        normalizeAndValidate(next);
        std::vector<PlacementRule> merged;
        merged.reserve(rules_.size() + next.size());
        for (const auto& r : rules_) {
            if (r.program != prog) merged.push_back(r);
        }
        for (auto& r : next) merged.push_back(std::move(r));
        if (merged == rules_) return false;
        rules_ = std::move(merged);
        ++stamp_;
        return true;
    }

    void resize(size_t n) {
        if (n == rules_.size()) return;
        const size_t prev = rules_.size();
        rules_.resize(n);
        for (size_t i = prev; i < n; ++i)
            rules_[i] = {"*", "*", allowed_.empty() ? std::string("cpu0") : allowed_.front(), "*"};
        ++stamp_;
    }
    void setStage(size_t row, const std::string& v) { setField(row, 0, v, &PlacementRule::stage); }
    void setParts(size_t row, const std::string& v) { setField(row, 1, v, &PlacementRule::parts); }
    void setDevice(size_t row, const std::string& v) { setField(row, 2, v, &PlacementRule::device); }
    void setProgram(size_t row, const std::string& v) { setField(row, 3, v, &PlacementRule::program); }

private:
    void normalizeAndValidate(std::vector<PlacementRule>& next) const {
        for (auto& r : next) {
            r.stage = std::string(detail::trim(r.stage));
            r.parts = std::string(detail::trim(r.parts));
            r.device = std::string(detail::trim(r.device));
            r.program = std::string(detail::trim(r.program));
            if (r.program.empty()) r.program = "*";
            validate(0, r.stage);
            validate(1, r.parts);
            validate(2, r.device);
            validate(3, r.program);
        }
    }
    void setField(size_t row, size_t col, std::string_view v, std::string PlacementRule::* field) {
        const std::string t{detail::trim(v)};
        if (row >= rules_.size()) throw Error("Row {} out of range [0, {})", row, rules_.size());
        validate(col, t);
        rules_[row].*field = t;
        ++stamp_;
    }
    void validate(size_t col, std::string_view t) const {
        if (col == 0 && t.empty()) throw Error("Placement stage must not be empty");
        if (col == 1 && !parsePartRange(t)) throw Error("Invalid parts range '{}'", t);
        if (col == 2) {
            if (t.empty()) throw Error("Placement device must not be empty");
            if (!allowed_.empty() && std::ranges::find(allowed_, t) == allowed_.end())
                throw Error("Unknown device '{}'", t);
        }
        if (col == 3 && t.empty()) throw Error("Placement program must not be empty");
    }

    std::vector<std::string> allowed_;
    std::vector<PlacementRule> rules_;
    uint64_t stamp_ = 1;
};

struct OpRow {
    std::string program;
    int64_t id = 0;
    std::string kind; // "run" | "copy"
    std::string path;
    int64_t part = 0;
    int64_t rows = 0;
    std::string device, backend, variant;
    double startUs = 0.0;
    double endUs = 0.0;
    double durUs = 0.0;
    bool operator==(const OpRow&) const = default;
};

struct EdgeRow {
    std::string program;
    int64_t from = -1, to = 0;
    std::string resource;
    int64_t part = 0;
    int64_t bytes = 0;
    bool crossDomain = false;
    bool operator==(const EdgeRow&) const = default;
};

/// Read-only таблицы `ops` и `edges` скомпилированных программ (`Compute::Compiled`).
class PlanTables final {
public:
    void update(const Compiled& compiled);

    void updateAll(std::vector<OpRow> nextOps, std::vector<EdgeRow> nextEdges) {
        if (nextOps != ops_) {
            ops_ = std::move(nextOps);
            ++opsStamp_;
        }
        if (nextEdges != edges_) {
            edges_ = std::move(nextEdges);
            ++edgesStamp_;
        }
    }

    size_t opsSize() const noexcept { return ops_.size(); }
    size_t edgesSize() const noexcept { return edges_.size(); }
    const std::vector<OpRow>& ops() const noexcept { return ops_; }
    uint64_t opsStamp() const noexcept { return opsStamp_; }
    const std::vector<EdgeRow>& edges() const noexcept { return edges_; }
    uint64_t edgesStamp() const noexcept { return edgesStamp_; }

private:
    std::vector<OpRow> ops_;
    std::vector<EdgeRow> edges_;
    uint64_t opsStamp_ = 1;
    uint64_t edgesStamp_ = 1;
};

} // namespace Compute
