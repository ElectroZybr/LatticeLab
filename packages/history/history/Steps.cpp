#include "Steps.hpp"

#include <algorithm>
#include <format>
#include <utility>

#include <Lattice/kernel/NodeViews.hpp>
#include <lattice-messages/Messages.hpp>

namespace History::detail {
namespace {

template<class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

std::string pathSegment(const Lattice::NodeSystem& nodes, Lattice::NodeId id) {
    const auto& node = nodes.registry.require(id);
    if (node.type() == Lattice::InvalidBlueprintId) return node.name;
    const auto type = nodes.blueprints.require(node.type()).shortName();
    return node.name.empty() ? type : std::format("{}:{}", type, node.name);
}

Lattice::ExportId resolveParamExport(const Lattice::NodeSystem& nodes, Lattice::NodeId root, const ParamStep& step) {
    if (isAlive(nodes, step.m.owner, step.m.ownerGeneration)) {
        const auto* entry = nodes.exports.get(step.m.id);
        if (entry && entry->owner == step.m.owner && entry->name == step.m.exportName &&
            entry->kind == Lattice::ExportKind::Param)
            return step.m.id;
    }
    const auto owner = resolveNode(nodes, root, step.m.owner, step.m.ownerGeneration, step.fallbackPath);
    return owner == Lattice::InvalidNodeId ? Lattice::InvalidExportId : nodes.exports.find(owner, step.m.exportName);
}

bool sameParamTarget(const ParamStep& a, const ParamStep& b) {
    if (a.m.owner == b.m.owner && a.m.ownerGeneration == b.m.ownerGeneration && a.m.exportName == b.m.exportName)
        return true;
    return !a.fallbackPath.empty() && a.fallbackPath == b.fallbackPath && a.m.exportName == b.m.exportName;
}

bool sameTableCellTarget(const TableCellStep& a, const TableCellStep& b) {
    if (a.m.row != b.m.row || a.m.column != b.m.column) return false;
    if (a.m.node == b.m.node && a.m.generation == b.m.generation) return true;
    return !a.fallbackPath.empty() && a.fallbackPath == b.fallbackPath;
}

template<typename T>
void mergeTrailing(std::vector<Step>& steps, size_t floor, T incoming, auto sameTargetFn, auto mergeIntoFn,
                   auto isNoOpFn) {
    for (size_t i = steps.size(); i > floor; --i) {
        auto* existing = std::get_if<T>(&steps[i - 1]);
        if (!existing) break;
        if (!sameTargetFn(*existing, incoming)) continue;
        mergeIntoFn(*existing, std::move(incoming));
        if (isNoOpFn(*existing)) steps.erase(steps.begin() + static_cast<ptrdiff_t>(i - 1));
        return;
    }
    if (!isNoOpFn(incoming)) steps.push_back(std::move(incoming));
}

bool applyParamStep(Lattice::NodeSystem& nodes, Lattice::NodeId root, const ParamStep& param, bool undoMode) {
    const Lattice::ExportId target = resolveParamExport(nodes, root, param);
    if (target == Lattice::InvalidExportId) {
        Lattice::Message::warning("History", "Export '{}' on '{}' is no longer available", param.m.exportName,
                                  param.fallbackPath);
        return false;
    }
    const auto& snap = undoMode ? param.m.before : param.m.after;
    ::ExportsView view{nodes};
    Lattice::ParamResult result;
    if (param.m.rangeChanged) {
        const Lattice::Value val = snap.link ? Lattice::Value{"&" + *snap.link} : snap.value;
        result = snap.rangeOverride ? view.setRange(target, *snap.rangeOverride, val) : view.resetRange(target, val);
    } else if (param.m.linkChanged && snap.link) {
        result = view.link(target, *snap.link);
    } else {
        result = nodes.exports.set(target, snap.value);
    }
    if (!result) {
        Lattice::Message::warning("History", "Failed to apply '{}': {}", param.m.exportName,
                                  result.rejection().message);
        return false;
    }
    return true;
}

bool applyTreeMoveStep(Lattice::NodeSystem& nodes, const Lattice::TreeMoveMutation& move, bool undoMode) {
    const Lattice::NodeId dstParent = undoMode ? move.oldParent : move.newParent;
    const uint64_t dstParentGen = undoMode ? move.oldParentGeneration : move.newParentGeneration;
    Lattice::NodeId dstBefore = undoMode ? move.oldBefore : move.newBefore;
    const uint64_t dstBeforeGen = undoMode ? move.oldBeforeGeneration : move.newBeforeGeneration;
    if (!isAlive(nodes, move.node, move.generation) || !isAlive(nodes, dstParent, dstParentGen)) {
        Lattice::Message::warning("History", "Moved node #{} or destination #{} is no longer active", move.node,
                                  dstParent);
        return false;
    }
    if (dstBefore != Lattice::InvalidNodeId &&
        (!isAlive(nodes, dstBefore, dstBeforeGen) || nodes.registry.require(dstBefore).parent != dstParent)) {
        Lattice::Message::warning("History", "Sibling #{} moved away; appending node #{} to end", dstBefore, move.node);
        dstBefore = Lattice::InvalidNodeId;
    }
    try {
        nodes.builder.move(move.node, dstParent, dstBefore);
        return true;
    } catch (const std::exception& error) {
        Lattice::Message::warning("History", "Failed to replay move of #{}: {}", move.node, error.what());
        return false;
    }
}

bool applyTableCellStep(Lattice::NodeSystem& nodes, Lattice::NodeId root, const TableCellStep& cell, bool undoMode) {
    const Lattice::NodeId node = resolveNode(nodes, root, cell.m.node, cell.m.generation, cell.fallbackPath);
    if (node == Lattice::InvalidNodeId) {
        Lattice::Message::warning("History", "Table node '{}' is no longer available", cell.fallbackPath);
        return false;
    }
    const Lattice::ExportId setAction = nodes.exports.find(node, "set");
    if (setAction == Lattice::InvalidExportId) {
        Lattice::Message::warning("History", "Table node '{}' has no 'set' action", cell.fallbackPath);
        return false;
    }
    const auto& value = undoMode ? cell.m.before : cell.m.after;
    try {
        Lattice::ActionContext ctx{node};
        const std::vector<Lattice::Value> args{Lattice::Value{cell.m.row}, Lattice::Value{cell.m.column},
                                               cloneValue(value)};
        nodes.exports.invoke(setAction, ctx, args);
        return true;
    } catch (const std::exception& error) {
        Lattice::Message::warning("History", "Failed to apply table cell {}[{}]: {}", cell.m.column, cell.m.row,
                                  error.what());
        return false;
    }
}

bool applyCustomStep(const Lattice::NodeSystem& nodes, const Lattice::CustomMutation& custom, bool undoMode) {
    if (custom.owner != Lattice::InvalidNodeId && !isAlive(nodes, custom.owner, custom.generation)) {
        Lattice::Message::warning("History", "Owner #{} of '{}' is no longer active", custom.owner, custom.label);
        return false;
    }
    const auto& fn = undoMode ? custom.undo : custom.redo;
    if (!fn) return false;
    try {
        const bool ok = fn();
        if (!ok) Lattice::Message::warning("History", "Custom step '{}' returned false", custom.label);
        return ok;
    } catch (const std::exception& error) {
        Lattice::Message::warning("History", "Custom step '{}' failed: {}", custom.label, error.what());
        return false;
    }
}

std::string joinNodeExport(std::string_view path, std::string_view name) {
    if (path.empty()) return std::string{name};
    if (path == "/") return std::format("/{}", name);
    return std::format("{}/{}", path, name);
}

} // namespace

Lattice::Value cloneValue(const Lattice::Value& value) {
    return std::visit(
        Overloaded{
            [](const Lattice::StringPtr& p) -> Lattice::Value { return p ? Lattice::Value{*p} : Lattice::Value{}; },
            [](const Lattice::ArrayPtr& p) -> Lattice::Value {
                if (!p) return Lattice::Value{};
                Lattice::Array out;
                out.reserve(p->size());
                for (const auto& item : *p) out.push_back(cloneValue(item));
                return Lattice::Value{std::move(out)};
            },
            [](const Lattice::ObjectPtr& p) -> Lattice::Value {
                if (!p) return Lattice::Value{};
                Lattice::Object out;
                out.reserve(p->size());
                for (const auto& [k, v] : *p) out.emplace(k, cloneValue(v));
                return Lattice::Value{std::move(out)};
            },
            [](const auto& scalar) -> Lattice::Value { return Lattice::Value{scalar}; },
        },
        static_cast<const Lattice::Value::variant&>(value));
}

bool valuesEqual(const Lattice::Value& a, const Lattice::Value& b) {
    if (a.index() != b.index()) return false;
    return std::visit(
        Overloaded{
            [&](const Lattice::StringPtr& lhs) {
                const auto& rhs = std::get<Lattice::StringPtr>(static_cast<const Lattice::Value::variant&>(b));
                return (!lhs || !rhs) ? lhs == rhs : *lhs == *rhs;
            },
            [&](const Lattice::ArrayPtr& lhs) {
                const auto& rhs = std::get<Lattice::ArrayPtr>(static_cast<const Lattice::Value::variant&>(b));
                return (!lhs || !rhs) ? lhs == rhs : std::ranges::equal(*lhs, *rhs, valuesEqual);
            },
            [&](const Lattice::ObjectPtr& lhs) {
                const auto& rhs = std::get<Lattice::ObjectPtr>(static_cast<const Lattice::Value::variant&>(b));
                if (!lhs || !rhs) return lhs == rhs;
                if (lhs->size() != rhs->size()) return false;
                return std::ranges::all_of(*lhs, [&](const auto& kv) {
                    const auto it = rhs->find(kv.first);
                    return it != rhs->end() && valuesEqual(kv.second, it->second);
                });
            },
            [&](const auto& lhs) {
                using T = std::decay_t<decltype(lhs)>;
                return lhs == std::get<T>(static_cast<const Lattice::Value::variant&>(b));
            },
        },
        static_cast<const Lattice::Value::variant&>(a));
}

Lattice::ParamSnapshot cloneSnapshot(const Lattice::ParamSnapshot& src) {
    Lattice::ParamSnapshot out{cloneValue(src.value), src.link, std::nullopt};
    if (src.rangeOverride) {
        out.rangeOverride =
            Lattice::ParamRange{cloneValue((*src.rangeOverride)[0]), cloneValue((*src.rangeOverride)[1])};
    }
    return out;
}

bool snapshotsEqual(const Lattice::ParamSnapshot& a, const Lattice::ParamSnapshot& b) {
    if (a.link != b.link || a.rangeOverride.has_value() != b.rangeOverride.has_value()) return false;
    if (a.rangeOverride && (!valuesEqual((*a.rangeOverride)[0], (*b.rangeOverride)[0]) ||
                            !valuesEqual((*a.rangeOverride)[1], (*b.rangeOverride)[1])))
        return false;
    return valuesEqual(a.value, b.value);
}

std::string captureNodePath(const Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::NodeId node) {
    if (node == Lattice::InvalidNodeId || !nodes.registry.get(node)) return {};
    std::vector<std::string> parts;
    size_t total = 0;
    for (auto cur = node; cur != Lattice::InvalidNodeId && cur != root;) {
        const auto* entry = nodes.registry.get(cur);
        if (!entry || entry->parent == Lattice::InvalidNodeId) break;
        parts.push_back(pathSegment(nodes, cur));
        total += 1 + parts.back().size();
        cur = entry->parent;
    }
    if (parts.empty()) return "/";
    std::string result;
    result.reserve(total);
    for (size_t i = parts.size(); i > 0; --i) {
        result.push_back('/');
        result.append(parts[i - 1]);
    }
    return result;
}

Lattice::NodeId resolveNodePath(const Lattice::NodeSystem& nodes, Lattice::NodeId root, std::string_view path) {
    if (path.empty() || !nodes.registry.get(root)) return Lattice::InvalidNodeId;
    if (path == "/") return root;
    Lattice::NodeId current = root;
    size_t pos = path.front() == '/' ? 1 : 0;
    while (pos < path.size()) {
        const size_t next = path.find('/', pos);
        const std::string_view seg = path.substr(pos, next - pos);
        if (!seg.empty()) {
            const auto children = nodes.registry.children(current);
            const auto it = std::ranges::find_if(children, [&](Lattice::NodeId child) {
                const auto* node = nodes.registry.get(child);
                return node && node->state == Lattice::NodeState::Active &&
                       (node->name == seg || pathSegment(nodes, child) == seg);
            });
            if (it == children.end()) return Lattice::InvalidNodeId;
            current = *it;
        }
        if (next == std::string_view::npos) break;
        pos = next + 1;
    }
    return current;
}

bool isAlive(const Lattice::NodeSystem& nodes, Lattice::NodeId id, uint64_t generation) {
    const auto* node = nodes.registry.get(id);
    return node && node->state == Lattice::NodeState::Active && nodes.registry.generation(id) == generation;
}

Lattice::NodeId resolveNode(const Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::NodeId id,
                            uint64_t generation, std::string_view fallbackPath) {
    if (isAlive(nodes, id, generation)) return id;
    const auto fallback = resolveNodePath(nodes, root, fallbackPath);
    if (fallback == Lattice::InvalidNodeId) return Lattice::InvalidNodeId;
    const auto* node = nodes.registry.get(fallback);
    return (node && node->state == Lattice::NodeState::Active) ? fallback : Lattice::InvalidNodeId;
}

ParamStep makeParamStep(const Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::ParamMutation param) {
    auto path = captureNodePath(nodes, root, param.owner);
    param.before = cloneSnapshot(param.before);
    param.after = cloneSnapshot(param.after);
    return {std::move(param), std::move(path)};
}

TableCellStep makeTableCellStep(const Lattice::NodeSystem& nodes, Lattice::NodeId root,
                                Lattice::TableCellMutation cell) {
    auto path = captureNodePath(nodes, root, cell.node);
    cell.before = cloneValue(cell.before);
    cell.after = cloneValue(cell.after);
    return {std::move(cell), std::move(path)};
}

void appendStep(std::vector<Step>& steps, size_t floor, Step step) {
    if (auto* param = std::get_if<ParamStep>(&step)) {
        mergeTrailing<ParamStep>(
            steps, floor, std::move(*param), sameParamTarget,
            [](ParamStep& dst, ParamStep src) {
                auto rangeAfter =
                    src.m.rangeChanged ? std::move(src.m.after.rangeOverride) : std::move(dst.m.after.rangeOverride);
                dst.m.after = std::move(src.m.after);
                dst.m.after.rangeOverride = std::move(rangeAfter);
                dst.m.rangeChanged = dst.m.rangeChanged || src.m.rangeChanged;
                dst.m.linkChanged = dst.m.linkChanged || src.m.linkChanged;
            },
            [](const ParamStep& s) { return snapshotsEqual(s.m.before, s.m.after); });
        return;
    }
    if (auto* cell = std::get_if<TableCellStep>(&step)) {
        mergeTrailing<TableCellStep>(
            steps, floor, std::move(*cell), sameTableCellTarget,
            [](TableCellStep& dst, TableCellStep src) { dst.m.after = std::move(src.m.after); },
            [](const TableCellStep& s) { return valuesEqual(s.m.before, s.m.after); });
        return;
    }
    steps.push_back(std::move(step));
}

std::string describeStepTarget(const Lattice::NodeSystem& nodes, Lattice::NodeId root, const Step& step) {
    return std::visit(Overloaded{
                          [](const ParamStep& p) { return joinNodeExport(p.fallbackPath, p.m.exportName); },
                          [&](const Lattice::TreeMoveMutation& m) { return captureNodePath(nodes, root, m.node); },
                          [](const TableCellStep& c) {
                              if (c.fallbackPath.empty()) return std::format("[{}].{}", c.m.row, c.m.column);
                              return std::format("{}[{}].{}", c.fallbackPath, c.m.row, c.m.column);
                          },
                          [&](const Lattice::CustomMutation& c) {
                              return c.owner == Lattice::InvalidNodeId ? std::string{}
                                                                       : captureNodePath(nodes, root, c.owner);
                          },
                      },
                      step);
}

std::string describeEntryTarget(const Lattice::NodeSystem& nodes, Lattice::NodeId root,
                                const std::vector<Step>& steps) {
    if (steps.empty()) return {};
    return describeStepTarget(nodes, root, steps.front());
}

bool applyStep(Lattice::NodeSystem& nodes, Lattice::NodeId root, const Step& step, bool undoMode) {
    return std::visit(Overloaded{
                          [&](const ParamStep& p) { return applyParamStep(nodes, root, p, undoMode); },
                          [&](const Lattice::TreeMoveMutation& m) { return applyTreeMoveStep(nodes, m, undoMode); },
                          [&](const TableCellStep& c) { return applyTableCellStep(nodes, root, c, undoMode); },
                          [&](const Lattice::CustomMutation& c) { return applyCustomStep(nodes, c, undoMode); },
                      },
                      step);
}

bool applyEntry(Lattice::NodeSystem& nodes, Lattice::NodeId root, bool* replayFlag, const Entry& entry, bool undoMode) {
    ReplayGuard guard{replayFlag};
    size_t applied = 0;
    if (undoMode) {
        for (size_t i = entry.steps.size(); i > 0; --i)
            if (applyStep(nodes, root, entry.steps[i - 1], true)) ++applied;
    } else {
        for (const auto& step : entry.steps)
            if (applyStep(nodes, root, step, false)) ++applied;
    }
    return applied > 0;
}

} // namespace History::detail
