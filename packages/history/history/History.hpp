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

#include "Stack.hpp"

namespace History {

/**
 * Coordinates domain-scoped undo/redo stacks over Lattice::Mutations.
 *
 * `param`, `tree`, `table`, `default`, and empty categories route to the `default` stack;
 * any other explicit domain category (such as `atoms` or `layout`) routes to its own stack.
 */
class Manager {
public:
    int64_t limit = 200;

    Manager();
    Manager(Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::NodeId owner = Lattice::InvalidNodeId);
    ~Manager();
    Manager(const Manager&) = delete;
    Manager& operator=(const Manager&) = delete;

    void attach(Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::NodeId owner = Lattice::InvalidNodeId);
    void setStacks(std::vector<Stack*> stacks);
    void maintain();

    Lattice::ParamResult setLimit(int64_t next);
    Lattice::NodeId addStack(const std::string& name);
    void removeStack(const std::string& name);
    void selectStack(std::string_view name);
    const std::string& activeStack() const;

    bool undo(std::string_view stack = {}, std::string* report = nullptr);
    bool redo(std::string_view stack = {}, std::string* report = nullptr);
    void jump(int64_t targetCursor, std::string_view stack = {});
    void clear(std::string_view stack = {});

    size_t undoCount(std::string_view stack = {}) const;
    size_t redoCount(std::string_view stack = {}) const;
    size_t stackCount() const;
    std::vector<std::string> stackNames() const;
    std::vector<Summary> list(std::string_view stack = {}) const;

    const Stack* findStack(std::string_view name = {}) const;
    Stack* findStack(std::string_view name = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace History
