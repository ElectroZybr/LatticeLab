#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/Exports.hpp>
#include <Lattice/kernel/NodeSystem.hpp>
#include <lattice-tools/TableAPI.hpp>

#include "Steps.hpp"

namespace History {

class Stack;

struct Summary {
    uint64_t id = 0;
    std::string label;
    std::string category;
    std::string target;
    size_t steps = 0;
    bool undone = false;
};

/**
 * Read-only Lattice::Table view over a History::Stack with 8-byte-aligned binary snapshots.
 */
class StackTable final : public Lattice::Table {
public:
    explicit StackTable(const Stack& stack) noexcept : stack_(stack) {}

    size_t rows() const noexcept override;
    size_t columns() const noexcept override { return 6; }
    Lattice::ColumnView column(size_t index) const override;
    void resize(size_t rows) override;
    bool columnReadable(size_t index) const override { return index < 6; }
    bool columnEditable(size_t /*index*/) const override { return false; }
    Lattice::Value cell(size_t column, size_t row) const override;
    bool readBinaryWindow(size_t first, size_t count, std::vector<std::byte>& out, uint64_t& stamp) const override;

protected:
    void* mutableElement(size_t column, size_t row) override;
    void writeElement(size_t column, size_t row, const void* value) override;

private:
    const Stack& stack_;
};

/**
 * Strict chronological undo/redo stack for a single domain with a monotonic cursor.
 */
class Stack {
public:
    int64_t limit = 200;

    Stack();
    ~Stack() = default;
    Stack(const Stack&) = delete;
    Stack& operator=(const Stack&) = delete;

    void attach(Lattice::NodeSystem& nodes, Lattice::NodeId root, std::string name);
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
    std::vector<Summary> list() const;
    std::shared_ptr<Lattice::Table> table() const noexcept { return table_; }

private:
    enum class StepOutcome { Applied, Skipped, Empty };

    StepOutcome stepOnce(bool undoMode, std::string* report);
    void trimLimit();

    Lattice::NodeSystem* nodes_ = nullptr;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    bool* replayFlag_ = nullptr;
    std::string name_ = "default";
    std::vector<detail::Entry> entries_;
    size_t cursor_ = 0;
    uint64_t stamp_ = 1;
    std::shared_ptr<StackTable> table_;
};

} // namespace History
