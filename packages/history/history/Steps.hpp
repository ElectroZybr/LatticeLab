#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <Lattice/kernel/Consts.hpp>
#include <Lattice/kernel/Mutations.hpp>
#include <Lattice/kernel/NodeSystem.hpp>

namespace History::detail {

struct ParamStep {
    Lattice::ParamMutation m;
    std::string fallbackPath;
};

struct TableCellStep {
    Lattice::TableCellMutation m;
    std::string fallbackPath;
};

using Step = std::variant<ParamStep, Lattice::TreeMoveMutation, TableCellStep, Lattice::CustomMutation>;

struct Entry {
    uint64_t id = 0;
    std::string label;
    std::string category;
    std::string target;
    std::string coalesceKey;
    std::vector<Step> steps;
};

struct OpenGroup {
    std::string label;
    std::string category;
    std::string coalesceKey;
    std::vector<Step> steps;
    std::vector<size_t> savepoints;
};

struct ReplayGuard {
    bool* flag = nullptr;
    explicit ReplayGuard(bool* target) noexcept : flag(target) {
        if (flag) *flag = true;
    }
    ~ReplayGuard() {
        if (flag) *flag = false;
    }
    ReplayGuard(const ReplayGuard&) = delete;
    ReplayGuard& operator=(const ReplayGuard&) = delete;
};

Lattice::Value cloneValue(const Lattice::Value& value);
bool valuesEqual(const Lattice::Value& a, const Lattice::Value& b);
Lattice::ParamSnapshot cloneSnapshot(const Lattice::ParamSnapshot& src);
bool snapshotsEqual(const Lattice::ParamSnapshot& a, const Lattice::ParamSnapshot& b);

std::string captureNodePath(const Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::NodeId node);
Lattice::NodeId resolveNodePath(const Lattice::NodeSystem& nodes, Lattice::NodeId root, std::string_view path);
bool isAlive(const Lattice::NodeSystem& nodes, Lattice::NodeId id, uint64_t generation);
Lattice::NodeId resolveNode(const Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::NodeId id,
                            uint64_t generation, std::string_view fallbackPath);

ParamStep makeParamStep(const Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::ParamMutation param);
TableCellStep makeTableCellStep(const Lattice::NodeSystem& nodes, Lattice::NodeId root,
                                Lattice::TableCellMutation cell);
void appendStep(std::vector<Step>& steps, size_t floor, Step step);

std::string describeStepTarget(const Lattice::NodeSystem& nodes, Lattice::NodeId root, const Step& step);
std::string describeEntryTarget(const Lattice::NodeSystem& nodes, Lattice::NodeId root, const std::vector<Step>& steps);

bool applyStep(Lattice::NodeSystem& nodes, Lattice::NodeId root, const Step& step, bool undoMode);
bool applyEntry(Lattice::NodeSystem& nodes, Lattice::NodeId root, bool* replayFlag, const Entry& entry, bool undoMode);

} // namespace History::detail
