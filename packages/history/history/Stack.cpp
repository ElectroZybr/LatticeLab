#include "Stack.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

#include <lattice-messages/Messages.hpp>
#include <lattice-tools/Exception.hpp>

namespace History {
namespace {
using StackError = Lattice::Exception<Stack>;
using TableError = Lattice::Exception<StackTable>;

struct ColumnSpec {
    std::string_view name;
    Lattice::TableType type;
    Lattice::BinaryColumnType binaryType;
};

constexpr std::array<ColumnSpec, 6> Columns = {{
    {"id", Lattice::tableType<int64_t>(), Lattice::BinaryColumnType::I64},
    {"state", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
    {"category", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
    {"target", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
    {"label", Lattice::tableType<std::string>(), Lattice::BinaryColumnType::Utf8},
    {"steps", Lattice::tableType<int64_t>(), Lattice::BinaryColumnType::I64},
}};

constexpr size_t align8(size_t bytes) noexcept { return (bytes + 7u) & ~size_t{7u}; }

void appendBytes(std::vector<std::byte>& out, const void* data, size_t size) {
    const auto* bytes = static_cast<const std::byte*>(data);
    out.insert(out.end(), bytes, bytes + size);
}

void pad8(std::vector<std::byte>& out) {
    const size_t padded = align8(out.size());
    if (padded > out.size()) out.resize(padded, std::byte{0});
}

uint64_t mixStamp(uint64_t a, uint64_t b, uint64_t c) noexcept {
    uint64_t h = a * 0x9e3779b97f4a7c15ull;
    h ^= (b + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
    h ^= (c + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ull;
    h ^= h >> 27;
    return h == 0 ? 1ull : h;
}

std::string_view entryState(const Stack& stack, size_t row) noexcept {
    return row < stack.cursor() ? "applied" : "undone";
}

std::string_view readUtf8Column(const Stack& stack, size_t column, size_t row) {
    const auto& item = stack.entry(row);
    switch (column) {
    case 1: return entryState(stack, row);
    case 2: return item.category;
    case 3: return item.target;
    case 4: return item.label;
    default: return {};
    }
}

void appendI64Column(std::vector<std::byte>& out, const Stack& stack, size_t begin, size_t rowCount, size_t column) {
    for (size_t i = 0; i < rowCount; ++i) {
        const auto& item = stack.entry(begin + i);
        const int64_t value = column == 0 ? static_cast<int64_t>(item.id) : static_cast<int64_t>(item.steps.size());
        appendBytes(out, &value, sizeof(value));
    }
    pad8(out);
}

void appendUtf8Column(std::vector<std::byte>& out, const Stack& stack, size_t begin, size_t rowCount, size_t column) {
    const size_t offsetsAt = out.size();
    out.resize(offsetsAt + (rowCount + 1) * sizeof(uint32_t), std::byte{0});
    uint32_t offset = 0;
    for (size_t i = 0; i < rowCount; ++i) {
        const std::string_view text = readUtf8Column(stack, column, begin + i);
        std::memcpy(out.data() + offsetsAt + i * sizeof(uint32_t), &offset, sizeof(uint32_t));
        if (!text.empty()) appendBytes(out, text.data(), text.size());
        offset += static_cast<uint32_t>(text.size());
    }
    std::memcpy(out.data() + offsetsAt + rowCount * sizeof(uint32_t), &offset, sizeof(uint32_t));
    pad8(out);
}

} // namespace

size_t StackTable::rows() const noexcept { return stack_.size(); }

Lattice::ColumnView StackTable::column(size_t index) const {
    if (index >= Columns.size()) throw TableError("Column index {} is out of range [0, {})", index, Columns.size());
    return {Columns[index].name, Columns[index].type, nullptr, stack_.size(), 0};
}

void StackTable::resize(size_t /*rows*/) { throw TableError("History table is read-only"); }

Lattice::Value StackTable::cell(size_t column, size_t row) const {
    if (column >= Columns.size()) throw TableError("Column index {} is out of range [0, {})", column, Columns.size());
    const auto& item = stack_.entry(row);
    switch (column) {
    case 0: return Lattice::Value{static_cast<int64_t>(item.id)};
    case 1: return Lattice::Value{std::string{entryState(stack_, row)}};
    case 2: return Lattice::Value{item.category};
    case 3: return Lattice::Value{item.target};
    case 4: return Lattice::Value{item.label};
    case 5: return Lattice::Value{static_cast<int64_t>(item.steps.size())};
    default: return {};
    }
}

bool StackTable::readBinaryWindow(size_t first, size_t count, std::vector<std::byte>& out, uint64_t& stamp) const {
    const size_t total = stack_.size();
    const size_t begin = std::min(total, first);
    const size_t rowCount = std::min(total - begin, count);
    const uint64_t next = mixStamp(stack_.stamp(), begin, rowCount);
    if (stamp != 0 && stamp == next) {
        out.clear();
        return true;
    }
    stamp = next;

    out.clear();
    out.reserve(32 + rowCount * 64);

    const uint32_t header[4] = {
        static_cast<uint32_t>(total),
        static_cast<uint32_t>(begin),
        static_cast<uint32_t>(rowCount),
        static_cast<uint32_t>(Columns.size()),
    };
    appendBytes(out, header, sizeof(header));
    std::array<uint8_t, Columns.size()> types{};
    for (size_t i = 0; i < Columns.size(); ++i) types[i] = static_cast<uint8_t>(Columns[i].binaryType);
    appendBytes(out, types.data(), types.size());
    pad8(out);

    for (size_t c = 0; c < Columns.size(); ++c) {
        if (Columns[c].binaryType == Lattice::BinaryColumnType::I64)
            appendI64Column(out, stack_, begin, rowCount, c);
        else
            appendUtf8Column(out, stack_, begin, rowCount, c);
    }
    return true;
}

void* StackTable::mutableElement(size_t /*column*/, size_t /*row*/) { throw TableError("History table is read-only"); }

void StackTable::writeElement(size_t /*column*/, size_t /*row*/, const void* /*value*/) {
    throw TableError("History table is read-only");
}

Stack::Stack() : table_(std::make_shared<StackTable>(*this)) {}

void Stack::attach(Lattice::NodeSystem& nodes, Lattice::NodeId root, std::string name) {
    nodes_ = &nodes;
    root_ = root;
    if (!name.empty()) name_ = std::move(name);
}

Lattice::ParamResult Stack::setLimit(int64_t next) {
    if (next < 0) return Lattice::reject(Lattice::ParamError::Range, "limit must be non-negative");
    limit = next;
    trimLimit();
    return {};
}

void Stack::push(detail::Entry entry) {
    if (cursor_ < entries_.size()) entries_.resize(cursor_);
    if (!entry.coalesceKey.empty() && cursor_ > 0) {
        auto& top = entries_[cursor_ - 1];
        if (top.coalesceKey == entry.coalesceKey && top.category == entry.category) {
            for (auto& step : entry.steps) detail::appendStep(top.steps, 0, std::move(step));
            if (top.steps.empty()) {
                entries_.pop_back();
                --cursor_;
            } else if (nodes_) {
                top.target = detail::describeEntryTarget(*nodes_, root_, top.steps);
            }
            ++stamp_;
            return;
        }
    }
    if (limit <= 0) {
        if (!entries_.empty()) {
            entries_.clear();
            cursor_ = 0;
        }
        ++stamp_;
        return;
    }
    entries_.push_back(std::move(entry));
    cursor_ = entries_.size();
    trimLimit();
    ++stamp_;
}

void Stack::adopt(Stack&& source) {
    limit = source.limit;
    entries_ = std::move(source.entries_);
    cursor_ = std::min(source.cursor_, entries_.size());
    source.entries_.clear();
    source.cursor_ = 0;
    ++source.stamp_;
    trimLimit();
    ++stamp_;
}

bool Stack::undo(std::string* report) {
    while (true) {
        const auto outcome = stepOnce(true, report);
        if (outcome == StepOutcome::Applied) return true;
        if (outcome == StepOutcome::Empty) return false;
    }
}

bool Stack::redo(std::string* report) {
    while (true) {
        const auto outcome = stepOnce(false, report);
        if (outcome == StepOutcome::Applied) return true;
        if (outcome == StepOutcome::Empty) return false;
    }
}

void Stack::jump(int64_t targetCursor) {
    if (targetCursor < 0 || static_cast<size_t>(targetCursor) > entries_.size())
        throw StackError("Cursor {} is out of range [0, {}]", targetCursor, entries_.size());
    const size_t desired = static_cast<size_t>(targetCursor);
    if (desired == cursor_) return;
    if (desired < cursor_) {
        const uint64_t stopAfterId = desired == 0 ? 0 : entries_[desired - 1].id;
        while (cursor_ > 0 && entries_[cursor_ - 1].id > stopAfterId) stepOnce(true, nullptr);
        return;
    }
    const uint64_t targetId = entries_[desired - 1].id;
    while (cursor_ < entries_.size() && entries_[cursor_].id <= targetId) stepOnce(false, nullptr);
}

void Stack::clear() {
    if (entries_.empty() && cursor_ == 0) return;
    entries_.clear();
    cursor_ = 0;
    ++stamp_;
}

const detail::Entry& Stack::entry(size_t index) const {
    if (index >= entries_.size()) throw StackError("Entry index {} is out of range [0, {})", index, entries_.size());
    return entries_[index];
}

std::vector<Summary> Stack::list() const {
    std::vector<Summary> out;
    out.reserve(entries_.size());
    for (size_t i = 0; i < entries_.size(); ++i) {
        const auto& item = entries_[i];
        out.push_back({item.id, item.label, item.category, item.target, item.steps.size(), i >= cursor_});
    }
    return out;
}

Stack::StepOutcome Stack::stepOnce(bool undoMode, std::string* report) {
    if (!nodes_) return StepOutcome::Empty;
    if (undoMode && cursor_ == 0) return StepOutcome::Empty;
    if (!undoMode && cursor_ >= entries_.size()) return StepOutcome::Empty;

    const size_t index = undoMode ? (cursor_ - 1) : cursor_;
    if (detail::applyEntry(*nodes_, root_, replayFlag_, entries_[index], undoMode)) {
        cursor_ = undoMode ? (cursor_ - 1) : (cursor_ + 1);
        if (report) *report = entries_[index].label;
        ++stamp_;
        return StepOutcome::Applied;
    }

    Lattice::Message::warning("History", "Skipped invalid {} entry '{}' ({})", undoMode ? "undo" : "redo",
                              entries_[index].label, entries_[index].category);
    entries_.erase(entries_.begin() + static_cast<ptrdiff_t>(index));
    if (undoMode) --cursor_;
    ++stamp_;
    return StepOutcome::Skipped;
}

void Stack::trimLimit() {
    const size_t cap = limit < 0 ? 0 : static_cast<size_t>(limit);
    if (entries_.size() <= cap) return;
    const size_t drop = entries_.size() - cap;
    entries_.erase(entries_.begin(), entries_.begin() + static_cast<ptrdiff_t>(drop));
    cursor_ = drop >= cursor_ ? 0 : (cursor_ - drop);
    ++stamp_;
}

} // namespace History
