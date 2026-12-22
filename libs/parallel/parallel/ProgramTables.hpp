#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <lattice-tools/Exception.hpp>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Program.hpp"

namespace Parallel {

struct PlacementRule {
    std::string stage;
    std::string parts;
    std::string device;

    bool operator==(const PlacementRule&) const = default;
};

struct PartRange {
    bool all = false;
    size_t begin = 0;
    size_t end = 0;

    bool matches(size_t part) const noexcept { return all || (part >= begin && part <= end); }
};

namespace detail {

inline std::string_view trimAscii(std::string_view text) noexcept {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
    return text;
}

inline std::optional<size_t> parseUnsigned(std::string_view text) noexcept {
    text = trimAscii(text);
    if (text.empty()) return std::nullopt;
    size_t value = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size()) return std::nullopt;
    return value;
}

inline std::string joinStrings(std::span<const std::string> items, std::string_view sep) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out += sep;
        out += items[i];
    }
    return out;
}

inline std::string formatIdRanges(std::span<const uint32_t> ids) {
    std::string out;
    size_t i = 0;
    while (i < ids.size()) {
        if (!out.empty()) out += ", ";
        const uint32_t begin = ids[i];
        uint32_t end = begin;
        while (i + 1 < ids.size() && ids[i + 1] == end + 1) {
            ++i;
            end = ids[i];
        }
        if (end > begin)
            out += std::format("{}..{}", begin, end);
        else
            out += std::format("{}", begin);
        ++i;
    }
    return out;
}

inline std::string formatInputs(std::span<const Input> inputs) {
    std::string out;
    size_t i = 0;
    while (i < inputs.size()) {
        if (!out.empty()) out += ", ";
        const auto& first = inputs[i];
        size_t j = i;
        while (j + 1 < inputs.size()) {
            const auto& cur = inputs[j];
            const auto& next = inputs[j + 1];
            const bool sameTag = next.name.tag == first.name.tag;
            const bool nextPart = next.part == cur.part + 1;
            const bool matchingProd = (first.producer == Input::StepStart && next.producer == Input::StepStart) ||
                                      (first.producer != Input::StepStart && next.producer != Input::StepStart &&
                                       next.producer == cur.producer + 1);
            if (!sameTag || !nextPart || !matchingProd) break;
            ++j;
        }
        const auto& last = inputs[j];
        if (i == j) {
            if (first.producer == Input::StepStart)
                out += std::format("{}(p{}@start)", first.name.text, first.part);
            else
                out += std::format("{}(p{}@{})", first.name.text, first.part, first.producer);
        } else if (first.producer == Input::StepStart) {
            out += std::format("{}(p{}..{}@start)", first.name.text, first.part, last.part);
        } else {
            out += std::format("{}(p{}..{}@{}..{})", first.name.text, first.part, last.part, first.producer,
                               last.producer);
        }
        i = j + 1;
    }
    return out;
}

} // namespace detail

/// Парсит диапазон частей: "*", "N" или "A..B" (с A <= B).
inline std::optional<PartRange> parsePartRange(std::string_view spec) noexcept {
    spec = detail::trimAscii(spec);
    if (spec.empty()) return std::nullopt;
    if (spec == "*") return PartRange{.all = true};
    if (const auto dots = spec.find(".."); dots != std::string_view::npos) {
        const auto first = detail::parseUnsigned(spec.substr(0, dots));
        const auto second = detail::parseUnsigned(spec.substr(dots + 2));
        if (!first || !second || *first > *second) return std::nullopt;
        return PartRange{.all = false, .begin = *first, .end = *second};
    }
    const auto single = detail::parseUnsigned(spec);
    if (!single) return std::nullopt;
    return PartRange{.all = false, .begin = *single, .end = *single};
}

/// Разрешает устройство для (stageName, part) по списку правил; побеждает последнее совпавшее правило.
inline std::string resolvePlacement(std::span<const PlacementRule> rules, std::string_view stageName, size_t part,
                                    std::string_view defaultDevice = "cpu0") {
    std::string resolved{defaultDevice};
    for (const auto& rule : rules) {
        const auto st = detail::trimAscii(rule.stage);
        const auto dev = detail::trimAscii(rule.device);
        if (st.empty() || dev.empty()) continue;
        if (st != "*" && st != stageName) continue;
        const auto range = parsePartRange(rule.parts);
        if (!range || !range->matches(part)) continue;
        resolved.assign(dev);
    }
    return resolved;
}

/// Активные части (всегда 0, плюс части, чья сигнатура устройств по стадиям отличается от 0).
inline std::vector<uint32_t> activeParts(std::span<const PlacementRule> rules, std::span<const std::string> stageNames,
                                         size_t slots) {
    std::vector<uint32_t> result;
    if (slots == 0) return result;
    result.push_back(0u);
    const auto signatureOf = [&](size_t part) {
        std::vector<std::string> sig;
        sig.reserve(stageNames.size());
        for (const auto& st : stageNames)
            if (st != "publish") sig.push_back(resolvePlacement(rules, st, part, "cpu0"));
        return sig;
    };
    const auto base = signatureOf(0);
    for (size_t part = 1; part < slots; ++part)
        if (signatureOf(part) != base) result.push_back(uint32_t(part));
    return result;
}

/// Потокобезопасная таблица правил размещения стадий/частей по устройствам (чистый C++, без `Lattice::Table`).
/// Каждая правка проверяет диапазон и устройство и увеличивает version()/stamp().
class PlacementTable final {
    using Error = Lattice::Exception<PlacementTable>;

public:
    explicit PlacementTable(std::vector<std::string> allowedDevices = {},
                            std::vector<PlacementRule> initial = {{"*", "*", "cpu0"}})
        : allowedDevices_(std::move(allowedDevices)) {
        for (const auto& rule : initial) (void)addRule(rule);
    }

    uint64_t version() const noexcept { return version_.load(std::memory_order_acquire); }

    uint64_t stamp() const noexcept {
        std::lock_guard lock(mutex_);
        return stamp_;
    }

    size_t size() const noexcept {
        std::lock_guard lock(mutex_);
        return rules_.size();
    }

    void setAllowedDevices(std::vector<std::string> devices) {
        std::lock_guard lock(mutex_);
        allowedDevices_ = std::move(devices);
    }

    std::vector<PlacementRule> rules() const {
        std::lock_guard lock(mutex_);
        return rules_;
    }

    size_t addRule(const PlacementRule& rule) {
        const std::string st{detail::trimAscii(rule.stage)};
        const std::string pts{detail::trimAscii(rule.parts)};
        const std::string dev{detail::trimAscii(rule.device)};
        std::lock_guard lock(mutex_);
        validateCell(0, st);
        validateCell(1, pts);
        validateCell(2, dev);
        const size_t row = rules_.size();
        rules_.push_back({st, pts, dev});
        bumpLocked();
        return row;
    }

    void setRule(size_t row, const PlacementRule& rule) {
        const std::string st{detail::trimAscii(rule.stage)};
        const std::string pts{detail::trimAscii(rule.parts)};
        const std::string dev{detail::trimAscii(rule.device)};
        std::lock_guard lock(mutex_);
        if (row >= rules_.size()) throw Error("Row {} is out of range [0, {})", row, rules_.size());
        validateCell(0, st);
        validateCell(1, pts);
        validateCell(2, dev);
        rules_[row] = {st, pts, dev};
        bumpLocked();
    }

    void setStage(size_t row, std::string_view val) {
        std::lock_guard lock(mutex_);
        setFieldUnlocked(row, 0, val, &PlacementRule::stage);
    }

    void setParts(size_t row, std::string_view val) {
        std::lock_guard lock(mutex_);
        setFieldUnlocked(row, 1, val, &PlacementRule::parts);
    }

    void setDevice(size_t row, std::string_view val) {
        std::lock_guard lock(mutex_);
        setFieldUnlocked(row, 2, val, &PlacementRule::device);
    }

    /// Атомарно заменяет всю таблицу правил; возвращает false, если набор правил не изменился.
    bool replaceRules(std::vector<PlacementRule> rules) {
        for (auto& rule : rules) {
            rule.stage = std::string(detail::trimAscii(rule.stage));
            rule.parts = std::string(detail::trimAscii(rule.parts));
            rule.device = std::string(detail::trimAscii(rule.device));
        }
        std::lock_guard lock(mutex_);
        for (const auto& rule : rules) {
            validateCell(0, rule.stage);
            validateCell(1, rule.parts);
            validateCell(2, rule.device);
        }
        if (rules == rules_) return false;
        rules_ = std::move(rules);
        bumpLocked();
        return true;
    }

    void resize(size_t newRows) {
        std::lock_guard lock(mutex_);
        resizeUnlocked(newRows);
    }

    std::unique_lock<std::mutex> lock() const { return std::unique_lock(mutex_); }
    const std::vector<PlacementRule>& entriesUnlocked() const noexcept { return rules_; }
    uint64_t stampUnlocked() const noexcept { return stamp_; }
    void resizeUnlocked(size_t newRows) {
        const size_t prev = rules_.size();
        if (newRows == prev) return;
        rules_.resize(newRows);
        if (newRows > prev) {
            const std::string fallbackDev = allowedDevices_.empty() ? std::string("cpu0") : allowedDevices_.front();
            for (size_t r = prev; r < newRows; ++r) rules_[r] = {"*", "*", fallbackDev};
        }
        bumpLocked();
    }
    void setStageUnlocked(size_t row, const std::string& val) { setFieldUnlocked(row, 0, val, &PlacementRule::stage); }
    void setPartsUnlocked(size_t row, const std::string& val) { setFieldUnlocked(row, 1, val, &PlacementRule::parts); }
    void setDeviceUnlocked(size_t row, const std::string& val) {
        setFieldUnlocked(row, 2, val, &PlacementRule::device);
    }

private:
    void setFieldUnlocked(size_t row, size_t col, std::string_view val, std::string PlacementRule::* field) {
        const std::string trimmed{detail::trimAscii(val)};
        if (row >= rules_.size()) throw Error("Row {} is out of range [0, {})", row, rules_.size());
        validateCell(col, trimmed);
        rules_[row].*field = trimmed;
        bumpLocked();
    }

    void validateCell(size_t column, std::string_view trimmed) const {
        if (column == 0) {
            if (trimmed.empty()) throw Error("Placement stage must not be empty (use '*' or a stage name)");
        } else if (column == 1) {
            if (!parsePartRange(trimmed))
                throw Error("Invalid parts range '{}'; expected '*', 'N', or 'A..B' with A <= B", trimmed);
        } else if (column == 2) {
            if (trimmed.empty()) throw Error("Placement device must not be empty");
            if (!allowedDevices_.empty() && std::ranges::find(allowedDevices_, trimmed) == allowedDevices_.end()) {
                throw Error("Unknown device '{}'; available: {}", trimmed, detail::joinStrings(allowedDevices_, ", "));
            }
        } else {
            throw Error("Column {} is out of range", column);
        }
    }

    void bumpLocked() noexcept {
        ++stamp_;
        version_.fetch_add(1, std::memory_order_release);
    }

    mutable std::mutex mutex_;
    std::vector<std::string> allowedDevices_;
    std::vector<PlacementRule> rules_;
    uint64_t stamp_ = 1;
    std::atomic<uint64_t> version_{1};
};

struct ProgramRow {
    int64_t id = 0;
    std::string kind;
    std::string stage;
    int64_t part = 0;
    std::string device;
    std::string inputs;
    std::string outputs;
    std::string after;
    double us = 0.0;

    bool operator==(const ProgramRow&) const = default;
};

/// Потокобезопасный read-only снимок текущей программы шага (чистый C++, без `Lattice::Table`).
class ProgramTable final {
public:
    void update(const Program& program, std::span<const std::string> stageNames,
                std::span<const std::string> deviceNames, std::span<const double> timingsUs = {}) {
        const auto devName = [&](uint32_t dev) -> std::string {
            if (dev == Instruction::AnyDevice) return "any";
            return dev < deviceNames.size() ? deviceNames[dev] : std::format("dev{}", dev);
        };
        const auto stageName = [&](uint32_t stage) -> std::string {
            return stage < stageNames.size() && !stageNames[stage].empty() ? stageNames[stage]
                                                                           : std::format("stage{}", stage);
        };

        std::vector<ProgramRow> next;
        const size_t n = program.instructions.size();
        next.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            const auto& inst = program.instructions[i];
            std::string outputsText;
            for (size_t k = 0; k < inst.outputs.size(); ++k) {
                if (k > 0) outputsText += ", ";
                outputsText += inst.outputs[k].text;
            }
            next.push_back(ProgramRow{
                .id = static_cast<int64_t>(i),
                .kind = inst.kind == InstructionKind::Run       ? "run"
                        : inst.kind == InstructionKind::Copy    ? "copy"
                        : inst.kind == InstructionKind::Publish ? "publish"
                                                                : "barrier",
                .stage = inst.kind == InstructionKind::Copy
                             ? (inst.copyField ? std::string(inst.copyField->text) : std::string("copy"))
                             : stageName(inst.stage),
                .part = static_cast<int64_t>(inst.part),
                .device = inst.kind == InstructionKind::Copy ? devName(inst.fromDevice) + " -> " + devName(inst.device)
                                                             : devName(inst.device),
                .inputs = detail::formatInputs(inst.inputs),
                .outputs = std::move(outputsText),
                .after = detail::formatIdRanges(inst.after),
                .us = i < timingsUs.size() ? timingsUs[i] : 0.0,
            });
        }

        std::lock_guard lock(mutex_);
        rows_ = std::move(next);
        ++stamp_;
    }

    uint64_t stamp() const noexcept {
        std::lock_guard lock(mutex_);
        return stamp_;
    }

    size_t size() const noexcept {
        std::lock_guard lock(mutex_);
        return rows_.size();
    }

    std::vector<ProgramRow> snapshot() const {
        std::lock_guard lock(mutex_);
        return rows_;
    }

    std::unique_lock<std::mutex> lock() const { return std::unique_lock(mutex_); }
    const std::vector<ProgramRow>& entriesUnlocked() const noexcept { return rows_; }
    uint64_t stampUnlocked() const noexcept { return stamp_; }

private:
    mutable std::mutex mutex_;
    std::vector<ProgramRow> rows_;
    uint64_t stamp_ = 1;
};

} // namespace Parallel
