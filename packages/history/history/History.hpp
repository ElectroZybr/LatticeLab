#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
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

/**
 * Chronological undo/redo journal over Lattice::Mutations with category and NodeId subtree filters.
 */
class Manager {
public:
    int64_t limit = 200;

    Manager();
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
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace History
