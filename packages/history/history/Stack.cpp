#include "Stack.hpp"

#include <algorithm>
#include <utility>

#include <lattice-messages/Messages.hpp>
#include <lattice-tools/Exception.hpp>

namespace History {
namespace {
using StackError = Lattice::Exception<Stack>;
} // namespace

void Stack::attach(Runtime rt, Lattice::NodeId root, std::string name) {
    rt_ = std::move(rt);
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
            } else if (rt_) {
                top.target = detail::describeEntryTarget(rt_, root_, top.steps);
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
    entry.undone = false;
    entries_.push_back(std::move(entry));
    cursor_ = entries_.size();
    trimLimit();
    ++stamp_;
}

void Stack::adopt(Stack&& source) {
    limit = source.limit;
    entries_ = std::move(source.entries_);
    cursor_ = std::min(source.cursor_, entries_.size());
    for (size_t i = 0; i < entries_.size(); ++i) entries_[i].undone = (i >= cursor_);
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
    if (!rt_) return StepOutcome::Empty;
    if (undoMode && cursor_ == 0) return StepOutcome::Empty;
    if (!undoMode && cursor_ >= entries_.size()) return StepOutcome::Empty;

    const size_t index = undoMode ? (cursor_ - 1) : cursor_;
    if (detail::applyEntry(rt_, root_, replayFlag_, entries_[index], undoMode)) {
        entries_[index].undone = undoMode;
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
