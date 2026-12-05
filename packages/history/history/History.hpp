#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/Mutations.hpp>
#include <Lattice/kernel/NodeSystem.hpp>

namespace History {

struct Filter {
    std::optional<Lattice::NodeId> subtree;
    std::optional<std::string> category;
};

struct Summary {
    uint64_t id = 0;
    std::string label;
    std::string category;
    size_t steps = 0;
    bool undone = false;
};

struct ParamStep {
    Lattice::ExportId id = Lattice::InvalidExportId;
    Lattice::NodeId owner = Lattice::InvalidNodeId;
    uint64_t ownerGeneration = 0;
    std::string fallbackPath;
    std::string exportName;
    Lattice::ParamSnapshot before;
    Lattice::ParamSnapshot after;
    bool rangeChanged = false;
    bool linkChanged = false;
};

struct TreeMoveStep {
    Lattice::NodeId node = Lattice::InvalidNodeId;
    uint64_t generation = 0;
    Lattice::NodeId oldParent = Lattice::InvalidNodeId;
    uint64_t oldParentGeneration = 0;
    Lattice::NodeId oldBefore = Lattice::InvalidNodeId;
    uint64_t oldBeforeGeneration = 0;
    Lattice::NodeId newParent = Lattice::InvalidNodeId;
    uint64_t newParentGeneration = 0;
    Lattice::NodeId newBefore = Lattice::InvalidNodeId;
    uint64_t newBeforeGeneration = 0;
};

struct TableCellStep {
    Lattice::NodeId node = Lattice::InvalidNodeId;
    uint64_t generation = 0;
    std::string fallbackPath;
    int64_t row = 0;
    std::string column;
    Lattice::Value before;
    Lattice::Value after;
};

struct CustomStep {
    Lattice::NodeId owner = Lattice::InvalidNodeId;
    uint64_t generation = 0;
    std::string category;
    std::string label;
    std::function<bool()> undo;
    std::function<bool()> redo;
};

using Step = std::variant<ParamStep, TreeMoveStep, TableCellStep, CustomStep>;

struct Entry {
    uint64_t id = 0;
    std::string label;
    std::string category;
    std::string coalesceKey;
    std::vector<Step> steps;
    bool undone = false;
    uint64_t undoneOrder = 0;
};

/**
 * Chronological undo/redo journal over Lattice::Mutations with category and NodeId subtree filters.
 */
class Manager {
public:
    int64_t limit = 200;

    Manager() = default;
    Manager(Lattice::NodeSystem& nodes, Lattice::NodeId root);
    ~Manager();
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    void attach(Lattice::NodeSystem& nodes, Lattice::NodeId root);
    Lattice::ParamResult setLimit(int64_t next);
    bool undo(const Filter& filter = {}, std::string* report = nullptr);
    bool redo(const Filter& filter = {}, std::string* report = nullptr);
    void clear();
    size_t undoCount(const Filter& filter = {}) const;
    size_t redoCount(const Filter& filter = {}) const;
    std::vector<Summary> list(const Filter& filter = {}) const;

private:
    struct OpenGroup {
        std::string label;
        std::string category;
        std::string coalesceKey;
        std::vector<Step> steps;
        std::vector<size_t> savepoints;
    };

    Lattice::NodeSystem* nodes_ = nullptr;
    Lattice::NodeId root_ = Lattice::InvalidNodeId;
    uint64_t rootGeneration_ = 0;
    uint64_t observer_ = 0;
    bool replaying_ = false;
    uint64_t nextId_ = 1;
    uint64_t undoneSeq_ = 0;
    std::vector<Entry> entries_;
    std::optional<OpenGroup> openGroup_;

    void onMutation(const Lattice::MutationEvent& event);
    void pushStep(Step step, std::string defaultLabel, std::string defaultCategory);
    void commitOpenGroup();
    void cancelOpenGroup();
    void appendEntry(Entry entry);
    void pruneUndone(const Entry& next);
    void trimLimit();

    bool applyEntry(const Entry& entry, bool undoMode);
    bool applyStep(const Step& step, bool undoMode);
    bool matches(const Entry& entry, const Filter& filter) const;
};

} // namespace History
