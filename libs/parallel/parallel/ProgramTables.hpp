#pragma once

#include <Lattice/kernel/BasicTable.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TableAPI.hpp>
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

inline void appendBytes(std::vector<std::byte>& out, const void* data, size_t bytes) {
    if (bytes == 0) return;
    const auto* ptr = static_cast<const std::byte*>(data);
    out.insert(out.end(), ptr, ptr + bytes);
}

inline void pad8(std::vector<std::byte>& out) {
    const size_t rem = out.size() & size_t{7};
    if (rem != 0) out.insert(out.end(), size_t{8} - rem, std::byte{0});
}

inline std::optional<Lattice::BinaryColumnType> binaryTypeOf(const Lattice::TableType& type) noexcept {
    using Bin = Lattice::BinaryColumnType;
    if (type.is<double>()) return Bin::F64;
    if (type.is<int64_t>()) return Bin::I64;
    if (type.is<bool>()) return Bin::Bool;
    if (type.is<std::string>()) return Bin::Utf8;
    return std::nullopt;
}

inline void writeBinaryColumn(const Lattice::ColumnView& view, Lattice::BinaryColumnType kind, size_t begin,
                              size_t rowCount, std::vector<std::byte>& out) {
    switch (kind) {
    case Lattice::BinaryColumnType::F64:
        appendBytes(out, view.values<double>().data() + begin, rowCount * sizeof(double));
        pad8(out);
        return;
    case Lattice::BinaryColumnType::I64:
        appendBytes(out, view.values<int64_t>().data() + begin, rowCount * sizeof(int64_t));
        pad8(out);
        return;
    case Lattice::BinaryColumnType::Bool: {
        const auto values = view.values<bool>();
        for (size_t i = 0; i < rowCount; ++i) out.push_back(static_cast<std::byte>(values[begin + i] ? 1 : 0));
        pad8(out);
        return;
    }
    case Lattice::BinaryColumnType::Utf8: {
        const auto values = view.values<std::string>();
        std::vector<uint32_t> offsets(rowCount + 1, 0);
        for (size_t i = 0; i < rowCount; ++i)
            offsets[i + 1] = offsets[i] + static_cast<uint32_t>(values[begin + i].size());
        appendBytes(out, offsets.data(), offsets.size() * sizeof(uint32_t));
        for (size_t i = 0; i < rowCount; ++i) appendBytes(out, values[begin + i].data(), values[begin + i].size());
        pad8(out);
        return;
    }
    default: return;
    }
}

inline bool writeBasicTableBinaryWindow(const Lattice::BasicTable& table, uint64_t currentStamp, size_t first,
                                        size_t count, std::vector<std::byte>& out, uint64_t& stamp) {
    if (stamp != 0 && stamp == currentStamp) {
        out.clear();
        return true;
    }
    const size_t colCount = table.columns();
    std::vector<Lattice::BinaryColumnType> kinds;
    kinds.reserve(colCount);
    for (size_t c = 0; c < colCount; ++c) {
        const auto encoded = binaryTypeOf(table.column(c).type());
        if (!encoded) {
            out.clear();
            return false;
        }
        kinds.push_back(*encoded);
    }
    const size_t total = table.rows();
    const size_t begin = std::min(total, first);
    const size_t rowCount = std::min(total - begin, count);
    out.clear();
    const uint32_t header[4]{static_cast<uint32_t>(total), static_cast<uint32_t>(begin),
                             static_cast<uint32_t>(rowCount), static_cast<uint32_t>(colCount)};
    appendBytes(out, header, sizeof(header));
    for (const auto kind : kinds) out.push_back(static_cast<std::byte>(kind));
    pad8(out);
    for (size_t c = 0; c < colCount; ++c) writeBinaryColumn(table.column(c), kinds[c], begin, rowCount, out);
    stamp = currentStamp;
    return true;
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

/// Прозрачная редактируемая таблица правил размещения стадий/частей по устройствам:
/// колонки `stage | parts | device`. Каждая правка проверяет диапазон и устройство и увеличивает version().
class PlacementTable final : public Lattice::Table {
    using Error = Lattice::Exception<PlacementTable>;

public:
    explicit PlacementTable(std::vector<std::string> allowedDevices = {},
                            std::vector<PlacementRule> initial = {{"*", "*", "cpu0"}})
        : allowedDevices_(std::move(allowedDevices)) {
        table_.addColumn<std::string>("stage");
        table_.addColumn<std::string>("parts");
        table_.addColumn<std::string>("device");
        for (const auto& rule : initial) (void)addRule(rule);
    }

    uint64_t version() const noexcept { return version_.load(std::memory_order_acquire); }

    void setAllowedDevices(std::vector<std::string> devices) {
        std::lock_guard lock(mutex_);
        allowedDevices_ = std::move(devices);
    }

    std::vector<PlacementRule> rules() const {
        std::lock_guard lock(mutex_);
        const size_t n = table_.rows();
        const auto stages = table_.values<std::string>("stage");
        const auto parts = table_.values<std::string>("parts");
        const auto devices = table_.values<std::string>("device");
        std::vector<PlacementRule> out;
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) out.push_back({stages[i], parts[i], devices[i]});
        return out;
    }

    size_t addRule(const PlacementRule& rule) {
        const std::string st{detail::trimAscii(rule.stage)};
        const std::string pts{detail::trimAscii(rule.parts)};
        const std::string dev{detail::trimAscii(rule.device)};
        std::lock_guard lock(mutex_);
        validateCell(0, st);
        validateCell(1, pts);
        validateCell(2, dev);
        const size_t row = table_.addRow();
        table_.values<std::string>("stage")[row] = st;
        table_.values<std::string>("parts")[row] = pts;
        table_.values<std::string>("device")[row] = dev;
        bumpLocked();
        return row;
    }

    void setRule(size_t row, const PlacementRule& rule) {
        const std::string st{detail::trimAscii(rule.stage)};
        const std::string pts{detail::trimAscii(rule.parts)};
        const std::string dev{detail::trimAscii(rule.device)};
        std::lock_guard lock(mutex_);
        if (row >= table_.rows()) throw Error("Row {} is out of range [0, {})", row, table_.rows());
        validateCell(0, st);
        validateCell(1, pts);
        validateCell(2, dev);
        table_.values<std::string>("stage")[row] = st;
        table_.values<std::string>("parts")[row] = pts;
        table_.values<std::string>("device")[row] = dev;
        bumpLocked();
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
        const size_t cur = table_.rows();
        if (cur == rules.size()) {
            const auto stages = table_.values<std::string>("stage");
            const auto parts = table_.values<std::string>("parts");
            const auto devices = table_.values<std::string>("device");
            bool same = true;
            for (size_t i = 0; i < cur; ++i) {
                if (stages[i] != rules[i].stage || parts[i] != rules[i].parts || devices[i] != rules[i].device) {
                    same = false;
                    break;
                }
            }
            if (same) return false;
        }
        table_.resize(rules.size());
        auto stages = table_.values<std::string>("stage");
        auto parts = table_.values<std::string>("parts");
        auto devices = table_.values<std::string>("device");
        for (size_t i = 0; i < rules.size(); ++i) {
            stages[i] = std::move(rules[i].stage);
            parts[i] = std::move(rules[i].parts);
            devices[i] = std::move(rules[i].device);
        }
        bumpLocked();
        return true;
    }

    size_t rows() const noexcept override {
        std::lock_guard lock(mutex_);
        return table_.rows();
    }
    size_t columns() const noexcept override { return 3; }

    Lattice::ColumnView column(size_t index) const override {
        std::lock_guard lock(mutex_);
        return table_.column(index);
    }

    bool columnReadable(size_t index) const override { return index < 3; }
    bool columnEditable(size_t index) const override { return index < 3; }

    Lattice::Value cell(size_t col, size_t row) const override {
        std::lock_guard lock(mutex_);
        return table_.cell(col, row);
    }

    Lattice::Array readRows(size_t first, size_t count) const override {
        std::lock_guard lock(mutex_);
        return table_.readRows(first, count);
    }

    bool readBinaryWindow(size_t first, size_t count, std::vector<std::byte>& out, uint64_t& stamp) const override {
        std::lock_guard lock(mutex_);
        return detail::writeBasicTableBinaryWindow(table_, stamp_, first, count, out, stamp);
    }

    void resize(size_t newRows) override {
        std::lock_guard lock(mutex_);
        const size_t prev = table_.rows();
        table_.resize(newRows);
        if (newRows > prev) {
            const std::string fallbackDev = allowedDevices_.empty() ? std::string("cpu0") : allowedDevices_.front();
            auto stages = table_.values<std::string>("stage");
            auto parts = table_.values<std::string>("parts");
            auto devices = table_.values<std::string>("device");
            for (size_t r = prev; r < newRows; ++r) {
                stages[r] = "*";
                parts[r] = "*";
                devices[r] = fallbackDev;
            }
        }
        if (newRows != prev) bumpLocked();
    }

protected:
    void* mutableElement(size_t column, size_t /*row*/) override {
        throw Error("Column {} is not directly addressable; use set()", column);
    }

    void writeElement(size_t column, size_t row, const void* value) override {
        const std::string trimmed{detail::trimAscii(*static_cast<const std::string*>(value))};
        std::lock_guard lock(mutex_);
        if (row >= table_.rows()) throw Error("Row {} is out of range [0, {})", row, table_.rows());
        validateCell(column, trimmed);
        const std::string_view colName = table_.column(column).name();
        table_.values<std::string>(colName)[row] = trimmed;
        bumpLocked();
    }

private:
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
    Lattice::BasicTable table_;
    uint64_t stamp_ = 1;
    std::atomic<uint64_t> version_{1};
};

/// Прозрачная read-only таблица текущей программы шага:
/// колонки `id | kind | stage | part | device | inputs | outputs | after | us`.
class ProgramTable final : public Lattice::Table {
    using Error = Lattice::Exception<ProgramTable>;

public:
    ProgramTable() { table_ = makeSchemaTable(); }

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

        Lattice::BasicTable next = makeSchemaTable();
        const size_t n = program.instructions.size();
        next.resize(n);

        auto colId = next.values<int64_t>("id");
        auto colKind = next.values<std::string>("kind");
        auto colStage = next.values<std::string>("stage");
        auto colPart = next.values<int64_t>("part");
        auto colDevice = next.values<std::string>("device");
        auto colInputs = next.values<std::string>("inputs");
        auto colOutputs = next.values<std::string>("outputs");
        auto colAfter = next.values<std::string>("after");
        auto colUs = next.values<double>("us");

        for (size_t i = 0; i < n; ++i) {
            const auto& inst = program.instructions[i];
            colId[i] = static_cast<int64_t>(i);
            colKind[i] = inst.kind == InstructionKind::Run       ? "run"
                         : inst.kind == InstructionKind::Copy    ? "copy"
                         : inst.kind == InstructionKind::Publish ? "publish"
                                                                 : "barrier";
            colPart[i] = static_cast<int64_t>(inst.part);
            colUs[i] = i < timingsUs.size() ? timingsUs[i] : 0.0;

            if (inst.kind == InstructionKind::Copy) {
                colStage[i] = inst.copyField ? std::string(inst.copyField->text) : std::string("copy");
                colDevice[i] = devName(inst.fromDevice) + " -> " + devName(inst.device);
            } else {
                colStage[i] = stageName(inst.stage);
                colDevice[i] = devName(inst.device);
            }

            colInputs[i] = detail::formatInputs(inst.inputs);

            std::string outputsText;
            for (size_t k = 0; k < inst.outputs.size(); ++k) {
                if (k > 0) outputsText += ", ";
                outputsText += inst.outputs[k].text;
            }
            colOutputs[i] = std::move(outputsText);

            colAfter[i] = detail::formatIdRanges(inst.after);
        }

        std::lock_guard lock(mutex_);
        table_ = std::move(next);
        ++stamp_;
    }

    uint64_t stamp() const noexcept {
        std::lock_guard lock(mutex_);
        return stamp_;
    }

    size_t rows() const noexcept override {
        std::lock_guard lock(mutex_);
        return table_.rows();
    }
    size_t columns() const noexcept override { return 9; }

    Lattice::ColumnView column(size_t index) const override {
        std::lock_guard lock(mutex_);
        return table_.column(index);
    }

    bool columnReadable(size_t index) const override { return index < 9; }
    bool columnEditable(size_t) const noexcept override { return false; }

    Lattice::Value cell(size_t col, size_t row) const override {
        std::lock_guard lock(mutex_);
        return table_.cell(col, row);
    }

    Lattice::Array readRows(size_t first, size_t count) const override {
        std::lock_guard lock(mutex_);
        return table_.readRows(first, count);
    }

    bool readBinaryWindow(size_t first, size_t count, std::vector<std::byte>& out, uint64_t& stamp) const override {
        std::lock_guard lock(mutex_);
        return detail::writeBasicTableBinaryWindow(table_, stamp_, first, count, out, stamp);
    }

    void resize(size_t) override { throw Error("Program table is read-only"); }

protected:
    void* mutableElement(size_t, size_t) override { throw Error("Program table is read-only"); }

private:
    static Lattice::BasicTable makeSchemaTable() {
        Lattice::BasicTable t;
        t.addColumn<int64_t>("id");
        t.addColumn<std::string>("kind");
        t.addColumn<std::string>("stage");
        t.addColumn<int64_t>("part");
        t.addColumn<std::string>("device");
        t.addColumn<std::string>("inputs");
        t.addColumn<std::string>("outputs");
        t.addColumn<std::string>("after");
        t.addColumn<double>("us");
        return t;
    }

    mutable std::mutex mutex_;
    Lattice::BasicTable table_;
    uint64_t stamp_ = 1;
};

} // namespace Parallel
