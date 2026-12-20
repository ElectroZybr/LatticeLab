#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/ExportTypes.hpp>

#include "Steps.hpp"

namespace History {

struct Summary {
    uint64_t id = 0;
    std::string label;
    std::string category;
    std::string target;
    size_t steps = 0;
    bool undone = false;
};

/**
 * Strict chronological undo/redo stack for a single domain with a monotonic cursor.
 */
class Stack {
public:
    int64_t limit = 200;

    Stack() = default;
    ~Stack() = default;
    Stack(const Stack&) = delete;
    Stack& operator=(const Stack&) = delete;

    void attach(Runtime rt, Lattice::NodeId root, std::string name);
    void setReplayFlag(bool* flag) noexcept { replayFlag_ = flag; }
    Lattice::ParamResult setLimit(int64_t next);

    void push(detail::Entry entry);
    void adopt(Stack&& source);
    bool undo(std::string* report = nullptr);
    bool redo(std::string* report = nullptr);
    void jump(int64_t targetCursor);
    void clear();

    const std::string& name() const noexcept { return name_; }
    size_t size() const noexcept { return entries_.size(); }
    size_t cursor() const noexcept { return cursor_; }
    size_t undoCount() const noexcept { return cursor_; }
    size_t redoCount() const noexcept { return entries_.size() - cursor_; }
    uint64_t stamp() const noexcept { return stamp_; }
    const detail::Entry& entry(size_t index) const;
    const std::vector<detail::Entry>& entries() const noexcept { return entries_; }
    std::vector<Summary> list() const;

private:
    enum class StepOutcome { Applied, Skipped, Empty };

    StepOutcome stepOnce(bool undoMode, std::string* report);
    void trimLimit();

    Runtime rt_;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    bool* replayFlag_ = nullptr;
    std::string name_ = "default";
    std::vector<detail::Entry> entries_;
    size_t cursor_ = 0;
    uint64_t stamp_ = 1;
};

} // namespace History
