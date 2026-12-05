#include "History.hpp"

#include <algorithm>
#include <format>
#include <utility>

#include <Lattice/kernel/NodeViews.hpp>
#include <lattice-logger/Logger.hpp>

namespace History {

namespace {

struct ReplayGuard {
    bool& flag;
    explicit ReplayGuard(bool& target) noexcept : flag(target) { flag = true; }
    ~ReplayGuard() { flag = false; }
};

Lattice::Value cloneValue(const Lattice::Value& value) {
    if (value.is<std::string>()) {
        const auto ptr = std::get<Lattice::StringPtr>(value);
        return ptr ? Lattice::Value{*ptr} : Lattice::Value{};
    }
    if (value.is<Lattice::Array>()) {
        Lattice::Array out;
        const auto& src = value.require<Lattice::Array>();
        out.reserve(src.size());
        for (const auto& item : src) out.push_back(cloneValue(item));
        return Lattice::Value{std::move(out)};
    }
    if (value.is<Lattice::Object>()) {
        Lattice::Object out;
        for (const auto& [k, v] : value.require<Lattice::Object>()) out.emplace(k, cloneValue(v));
        return Lattice::Value{std::move(out)};
    }
    return value;
}

bool valuesEqual(const Lattice::Value& a, const Lattice::Value& b) {
    if (a.index() != b.index()) return false;
    if (a.is<std::string>()) {
        const auto ptrA = std::get<Lattice::StringPtr>(a);
        const auto ptrB = std::get<Lattice::StringPtr>(b);
        if (!ptrA || !ptrB) return ptrA == ptrB;
        return *ptrA == *ptrB;
    }
    if (a.is<Lattice::Array>()) {
        const auto& lhs = a.require<Lattice::Array>();
        const auto& rhs = b.require<Lattice::Array>();
        if (lhs.size() != rhs.size()) return false;
        for (size_t i = 0; i < lhs.size(); ++i)
            if (!valuesEqual(lhs[i], rhs[i])) return false;
        return true;
    }
    if (a.is<Lattice::Object>()) {
        const auto& lhs = a.require<Lattice::Object>();
        const auto& rhs = b.require<Lattice::Object>();
        if (lhs.size() != rhs.size()) return false;
        for (const auto& [k, v] : lhs) {
            const auto it = rhs.find(k);
            if (it == rhs.end() || !valuesEqual(v, it->second)) return false;
        }
        return true;
    }
    return std::visit(
        [&](const auto& lhs) -> bool {
            using T = std::decay_t<decltype(lhs)>;
            if constexpr (std::is_same_v<T, Lattice::StringPtr> || std::is_same_v<T, Lattice::ArrayPtr> ||
                          std::is_same_v<T, Lattice::ObjectPtr>) {
                return false;
            } else {
                return lhs == std::get<T>(static_cast<const Lattice::Value::variant&>(b));
            }
        },
        static_cast<const Lattice::Value::variant&>(a));
}

Lattice::ParamSnapshot cloneSnapshot(const Lattice::ParamSnapshot& src) {
    Lattice::ParamSnapshot out;
    out.value = cloneValue(src.value);
    out.link = src.link;
    if (src.rangeOverride) {
        out.rangeOverride =
            Lattice::ParamRange{cloneValue((*src.rangeOverride)[0]), cloneValue((*src.rangeOverride)[1])};
    }
    return out;
}

bool snapshotsEqual(const Lattice::ParamSnapshot& a, const Lattice::ParamSnapshot& b) {
    if (a.link != b.link) return false;
    if (a.rangeOverride.has_value() != b.rangeOverride.has_value()) return false;
    if (a.rangeOverride && (!valuesEqual((*a.rangeOverride)[0], (*b.rangeOverride)[0]) ||
                            !valuesEqual((*a.rangeOverride)[1], (*b.rangeOverride)[1])))
        return false;
    return valuesEqual(a.value, b.value);
}

std::string pathSegment(const Lattice::NodeSystem& nodes, Lattice::NodeId id) {
    const auto& node = nodes.registry.require(id);
    if (node.type() == Lattice::InvalidBlueprintId) return node.name;
    const auto type = nodes.blueprints.require(node.type()).shortName();
    return node.name.empty() ? type : std::format("{}:{}", type, node.name);
}

std::string captureNodePath(const Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::NodeId node) {
    if (node == Lattice::InvalidNodeId || !nodes.registry.get(node)) return {};
    if (node == root) return "/";
    std::string result;
    for (auto cur = node; cur != Lattice::InvalidNodeId && cur != root;) {
        const auto* entry = nodes.registry.get(cur);
        if (!entry || entry->parent == Lattice::InvalidNodeId) break;
        result.insert(0, "/" + pathSegment(nodes, cur));
        cur = entry->parent;
    }
    return result.empty() ? "/" : result;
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

Lattice::NodeId resolveParamOwner(const Lattice::NodeSystem& nodes, Lattice::NodeId root, const ParamStep& step) {
    if (isAlive(nodes, step.owner, step.ownerGeneration)) return step.owner;
    const auto fallback = resolveNodePath(nodes, root, step.fallbackPath);
    if (fallback == Lattice::InvalidNodeId) return Lattice::InvalidNodeId;
    const auto* node = nodes.registry.get(fallback);
    return (node && node->state == Lattice::NodeState::Active) ? fallback : Lattice::InvalidNodeId;
}

Lattice::ExportId resolveParamExport(const Lattice::NodeSystem& nodes, Lattice::NodeId root, const ParamStep& step) {
    if (isAlive(nodes, step.owner, step.ownerGeneration)) {
        const auto* entry = nodes.exports.get(step.id);
        if (entry && entry->owner == step.owner && entry->name == step.exportName &&
            entry->kind == Lattice::ExportKind::Param)
            return step.id;
    }
    const auto owner = resolveParamOwner(nodes, root, step);
    return owner == Lattice::InvalidNodeId ? Lattice::InvalidExportId : nodes.exports.find(owner, step.exportName);
}

bool sameParamTarget(const ParamStep& a, const ParamStep& b) {
    if (a.owner == b.owner && a.ownerGeneration == b.ownerGeneration && a.exportName == b.exportName) return true;
    return !a.fallbackPath.empty() && a.fallbackPath == b.fallbackPath && a.exportName == b.exportName;
}

void mergeParamStep(std::vector<Step>& steps, size_t floor, ParamStep incoming) {
    for (size_t i = steps.size(); i > floor; --i) {
        auto* existing = std::get_if<ParamStep>(&steps[i - 1]);
        if (!existing) break;
        if (!sameParamTarget(*existing, incoming)) continue;
        auto rangeAfter =
            incoming.rangeChanged ? std::move(incoming.after.rangeOverride) : std::move(existing->after.rangeOverride);
        existing->after = std::move(incoming.after);
        existing->after.rangeOverride = std::move(rangeAfter);
        existing->rangeChanged = existing->rangeChanged || incoming.rangeChanged;
        existing->linkChanged = existing->linkChanged || incoming.linkChanged;
        if (snapshotsEqual(existing->before, existing->after))
            steps.erase(steps.begin() + static_cast<ptrdiff_t>(i - 1));
        return;
    }
    if (!snapshotsEqual(incoming.before, incoming.after)) steps.push_back(std::move(incoming));
}

Lattice::NodeId resolveTableNode(const Lattice::NodeSystem& nodes, Lattice::NodeId root, const TableCellStep& step) {
    if (isAlive(nodes, step.node, step.generation)) return step.node;
    const auto fallback = resolveNodePath(nodes, root, step.fallbackPath);
    if (fallback == Lattice::InvalidNodeId) return Lattice::InvalidNodeId;
    const auto* node = nodes.registry.get(fallback);
    return (node && node->state == Lattice::NodeState::Active) ? fallback : Lattice::InvalidNodeId;
}

bool sameTableCellTarget(const TableCellStep& a, const TableCellStep& b) {
    if (a.row != b.row || a.column != b.column) return false;
    if (a.node == b.node && a.generation == b.generation) return true;
    return !a.fallbackPath.empty() && a.fallbackPath == b.fallbackPath;
}

void mergeTableCellStep(std::vector<Step>& steps, size_t floor, TableCellStep incoming) {
    for (size_t i = steps.size(); i > floor; --i) {
        auto* existing = std::get_if<TableCellStep>(&steps[i - 1]);
        if (!existing) break;
        if (!sameTableCellTarget(*existing, incoming)) continue;
        existing->after = std::move(incoming.after);
        if (valuesEqual(existing->before, existing->after)) steps.erase(steps.begin() + static_cast<ptrdiff_t>(i - 1));
        return;
    }
    if (!valuesEqual(incoming.before, incoming.after)) steps.push_back(std::move(incoming));
}

bool stepsOverlap(const std::vector<Step>& a, const std::vector<Step>& b) {
    for (const auto& sa : a) {
        for (const auto& sb : b) {
            if (const auto* pa = std::get_if<ParamStep>(&sa); pa) {
                if (const auto* pb = std::get_if<ParamStep>(&sb); pb && sameParamTarget(*pa, *pb)) return true;
            } else if (const auto* ma = std::get_if<TreeMoveStep>(&sa); ma) {
                if (const auto* mb = std::get_if<TreeMoveStep>(&sb);
                    mb && ma->node == mb->node && ma->generation == mb->generation)
                    return true;
            } else if (const auto* ta = std::get_if<TableCellStep>(&sa); ta) {
                if (const auto* tb = std::get_if<TableCellStep>(&sb); tb && sameTableCellTarget(*ta, *tb)) return true;
            }
        }
    }
    return false;
}

bool isNoOpParam(const Step& step) {
    if (const auto* param = std::get_if<ParamStep>(&step)) return snapshotsEqual(param->before, param->after);
    if (const auto* cell = std::get_if<TableCellStep>(&step)) return valuesEqual(cell->before, cell->after);
    return false;
}

bool applyParamStep(Lattice::NodeSystem& nodes, Lattice::NodeId root, const ParamStep& param, bool undoMode) {
    const Lattice::ExportId target = resolveParamExport(nodes, root, param);
    if (target == Lattice::InvalidExportId) {
        Logger::warning("History", "Export '{}' on '{}' is no longer available", param.exportName, param.fallbackPath);
        return false;
    }
    const auto& snap = undoMode ? param.before : param.after;
    ::ExportsView view{nodes};
    Lattice::ParamResult result;
    if (param.rangeChanged) {
        const Lattice::Value val = snap.link ? Lattice::Value{"&" + *snap.link} : snap.value;
        result = snap.rangeOverride ? view.setRange(target, *snap.rangeOverride, val) : view.resetRange(target, val);
    } else if (param.linkChanged && snap.link) {
        result = view.link(target, *snap.link);
    } else {
        result = nodes.exports.set(target, snap.value);
    }
    if (!result) {
        Logger::warning("History", "Failed to apply '{}': {}", param.exportName, result.rejection().message);
        return false;
    }
    return true;
}

bool applyTreeMoveStep(Lattice::NodeSystem& nodes, const TreeMoveStep& move, bool undoMode) {
    const Lattice::NodeId dstParent = undoMode ? move.oldParent : move.newParent;
    const uint64_t dstParentGen = undoMode ? move.oldParentGeneration : move.newParentGeneration;
    Lattice::NodeId dstBefore = undoMode ? move.oldBefore : move.newBefore;
    const uint64_t dstBeforeGen = undoMode ? move.oldBeforeGeneration : move.newBeforeGeneration;
    if (!isAlive(nodes, move.node, move.generation) || !isAlive(nodes, dstParent, dstParentGen)) {
        Logger::warning("History", "Moved node #{} or destination #{} is no longer active", move.node, dstParent);
        return false;
    }
    if (dstBefore != Lattice::InvalidNodeId &&
        (!isAlive(nodes, dstBefore, dstBeforeGen) || nodes.registry.require(dstBefore).parent != dstParent)) {
        Logger::warning("History", "Sibling #{} moved away; appending node #{} to end", dstBefore, move.node);
        dstBefore = Lattice::InvalidNodeId;
    }
    try {
        nodes.builder.move(move.node, dstParent, dstBefore);
        return true;
    } catch (const std::exception& error) {
        Logger::warning("History", "Failed to replay move of #{}: {}", move.node, error.what());
        return false;
    }
}

bool applyTableCellStep(Lattice::NodeSystem& nodes, Lattice::NodeId root, const TableCellStep& cell, bool undoMode) {
    const Lattice::NodeId node = resolveTableNode(nodes, root, cell);
    if (node == Lattice::InvalidNodeId) {
        Logger::warning("History", "Table node '{}' is no longer available", cell.fallbackPath);
        return false;
    }
    const Lattice::ExportId setAction = nodes.exports.find(node, "set");
    if (setAction == Lattice::InvalidExportId) {
        Logger::warning("History", "Table node '{}' has no 'set' action", cell.fallbackPath);
        return false;
    }
    const auto& value = undoMode ? cell.before : cell.after;
    try {
        Lattice::ActionContext ctx{node};
        const std::vector<Lattice::Value> args{Lattice::Value{cell.row}, Lattice::Value{cell.column},
                                               cloneValue(value)};
        nodes.exports.invoke(setAction, ctx, args);
        return true;
    } catch (const std::exception& error) {
        Logger::warning("History", "Failed to apply table cell {}[{}]: {}", cell.column, cell.row, error.what());
        return false;
    }
}

bool applyCustomStep(const Lattice::NodeSystem& nodes, const CustomStep& custom, bool undoMode) {
    if (custom.owner != Lattice::InvalidNodeId && !isAlive(nodes, custom.owner, custom.generation)) {
        Logger::warning("History", "Owner #{} of '{}' is no longer active", custom.owner, custom.label);
        return false;
    }
    const auto& fn = undoMode ? custom.undo : custom.redo;
    if (!fn) return false;
    try {
        const bool ok = fn();
        if (!ok) Logger::warning("History", "Custom step '{}' returned false", custom.label);
        return ok;
    } catch (const std::exception& error) {
        Logger::warning("History", "Custom step '{}' failed: {}", custom.label, error.what());
        return false;
    }
}

} // namespace

Manager::Manager(Lattice::NodeSystem& nodes, Lattice::NodeId root) { attach(nodes, root); }

void Manager::attach(Lattice::NodeSystem& nodes, Lattice::NodeId root) {
    if (nodes_ && observer_ != 0) nodes_->mutations.unobserve(observer_);
    nodes_ = &nodes;
    root_ = root;
    rootGeneration_ = nodes_->registry.generation(root);
    observer_ = nodes_->mutations.observe([this](const Lattice::MutationEvent& event) { onMutation(event); });
}

Manager::~Manager() {
    if (nodes_ && observer_ != 0) nodes_->mutations.unobserve(observer_);
}

void Manager::onMutation(const Lattice::MutationEvent& event) {
    if (replaying_) return;

    if (const auto* begin = std::get_if<Lattice::GroupBegin>(&event)) {
        if (!openGroup_) {
            openGroup_ = OpenGroup{begin->label, begin->category, begin->coalesceKey, {}, {0}};
        } else {
            openGroup_->savepoints.push_back(openGroup_->steps.size());
        }
        return;
    }
    if (std::holds_alternative<Lattice::GroupCommit>(event)) {
        if (!openGroup_) return;
        if (openGroup_->savepoints.size() > 1)
            openGroup_->savepoints.pop_back();
        else
            commitOpenGroup();
        return;
    }
    if (std::holds_alternative<Lattice::GroupCancel>(event)) {
        if (openGroup_) cancelOpenGroup();
        return;
    }
    if (const auto* param = std::get_if<Lattice::ParamMutation>(&event)) {
        ParamStep step{
            .id = param->id,
            .owner = param->owner,
            .ownerGeneration = param->ownerGeneration,
            .fallbackPath = captureNodePath(*nodes_, root_, param->owner),
            .exportName = param->exportName,
            .before = cloneSnapshot(param->before),
            .after = cloneSnapshot(param->after),
            .rangeChanged = param->rangeChanged,
            .linkChanged = param->linkChanged,
        };
        if (snapshotsEqual(step.before, step.after)) return;
        pushStep(std::move(step), param->exportName, "param");
        return;
    }
    if (const auto* move = std::get_if<Lattice::TreeMoveMutation>(&event)) {
        TreeMoveStep step{
            .node = move->node,
            .generation = move->generation,
            .oldParent = move->oldParent,
            .oldParentGeneration = move->oldParentGeneration,
            .oldBefore = move->oldBefore,
            .oldBeforeGeneration = move->oldBeforeGeneration,
            .newParent = move->newParent,
            .newParentGeneration = move->newParentGeneration,
            .newBefore = move->newBefore,
            .newBeforeGeneration = move->newBeforeGeneration,
        };
        pushStep(std::move(step), "move", "tree");
        return;
    }
    if (const auto* cell = std::get_if<Lattice::TableCellMutation>(&event)) {
        TableCellStep step{
            .node = cell->node,
            .generation = cell->generation,
            .fallbackPath = captureNodePath(*nodes_, root_, cell->node),
            .row = cell->row,
            .column = cell->column,
            .before = cloneValue(cell->before),
            .after = cloneValue(cell->after),
        };
        if (valuesEqual(step.before, step.after)) return;
        pushStep(std::move(step), cell->column, "table");
        return;
    }
    if (const auto* custom = std::get_if<Lattice::CustomMutation>(&event)) {
        std::string category = custom->category.empty() ? "action" : custom->category;
        std::string label = custom->label.empty() ? category : custom->label;
        CustomStep step{
            .owner = custom->owner,
            .generation = custom->generation,
            .category = category,
            .label = label,
            .undo = custom->undo,
            .redo = custom->redo,
        };
        pushStep(std::move(step), std::move(label), std::move(category));
    }
}

void Manager::pushStep(Step step, std::string defaultLabel, std::string defaultCategory) {
    if (openGroup_) {
        if (openGroup_->category.empty()) openGroup_->category = std::move(defaultCategory);
        if (openGroup_->label.empty()) openGroup_->label = std::move(defaultLabel);
        const size_t floor = openGroup_->savepoints.empty() ? 0 : openGroup_->savepoints.back();
        if (auto* param = std::get_if<ParamStep>(&step))
            mergeParamStep(openGroup_->steps, floor, std::move(*param));
        else if (auto* cell = std::get_if<TableCellStep>(&step))
            mergeTableCellStep(openGroup_->steps, floor, std::move(*cell));
        else
            openGroup_->steps.push_back(std::move(step));
        return;
    }
    Entry entry;
    entry.id = nextId_++;
    entry.label = std::move(defaultLabel);
    entry.category = std::move(defaultCategory);
    entry.steps.push_back(std::move(step));
    appendEntry(std::move(entry));
}

void Manager::commitOpenGroup() {
    auto group = std::move(*openGroup_);
    openGroup_.reset();
    std::erase_if(group.steps, isNoOpParam);
    if (group.steps.empty()) return;
    Entry entry;
    entry.id = nextId_++;
    entry.label = group.label.empty() ? "group" : std::move(group.label);
    entry.category = group.category.empty() ? "param" : std::move(group.category);
    entry.coalesceKey = std::move(group.coalesceKey);
    entry.steps = std::move(group.steps);
    appendEntry(std::move(entry));
}

void Manager::cancelOpenGroup() {
    const size_t floor = openGroup_->savepoints.empty() ? 0 : openGroup_->savepoints.back();
    {
        ReplayGuard guard{replaying_};
        for (size_t i = openGroup_->steps.size(); i > floor; --i) (void)applyStep(openGroup_->steps[i - 1], true);
    }
    openGroup_->steps.resize(floor);
    if (!openGroup_->savepoints.empty()) openGroup_->savepoints.pop_back();
    if (openGroup_->savepoints.empty()) openGroup_.reset();
}

void Manager::appendEntry(Entry entry) {
    pruneUndone(entry);
    if (!entry.coalesceKey.empty()) {
        for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
            if (it->undone) continue;
            if (it->coalesceKey == entry.coalesceKey && it->category == entry.category) {
                for (auto& step : entry.steps) {
                    if (auto* param = std::get_if<ParamStep>(&step))
                        mergeParamStep(it->steps, 0, std::move(*param));
                    else if (auto* cell = std::get_if<TableCellStep>(&step))
                        mergeTableCellStep(it->steps, 0, std::move(*cell));
                    else
                        it->steps.push_back(std::move(step));
                }
                if (it->steps.empty()) entries_.erase(std::prev(it.base()));
                return;
            }
            break;
        }
    }
    entries_.push_back(std::move(entry));
    trimLimit();
}

Lattice::ParamResult Manager::setLimit(int64_t next) {
    if (next < 0) return Lattice::reject(Lattice::ParamError::Range, "limit must be non-negative");
    limit = next;
    trimLimit();
    return {};
}

void Manager::pruneUndone(const Entry& next) {
    std::erase_if(entries_, [&](const Entry& entry) {
        return entry.undone && (entry.category == next.category || stepsOverlap(entry.steps, next.steps));
    });
}

void Manager::trimLimit() {
    const size_t cap = limit < 0 ? 0 : static_cast<size_t>(limit);
    while (entries_.size() > cap) entries_.erase(entries_.begin());
}

bool Manager::undo(const Filter& filter, std::string* report) {
    if (!nodes_) return false;
    while (true) {
        auto it = entries_.end();
        for (auto cur = entries_.rbegin(); cur != entries_.rend(); ++cur) {
            if (!cur->undone && matches(*cur, filter)) {
                it = std::prev(cur.base());
                break;
            }
        }
        if (it == entries_.end()) return false;
        if (applyEntry(*it, true)) {
            it->undone = true;
            it->undoneOrder = ++undoneSeq_;
            if (report) *report = it->label;
            return true;
        }
        Logger::warning("History", "Skipped invalid undo entry '{}' ({})", it->label, it->category);
        entries_.erase(it);
    }
}

bool Manager::redo(const Filter& filter, std::string* report) {
    if (!nodes_) return false;
    while (true) {
        auto best = entries_.end();
        for (auto cur = entries_.begin(); cur != entries_.end(); ++cur) {
            if (!cur->undone || !matches(*cur, filter)) continue;
            if (best == entries_.end() || cur->undoneOrder > best->undoneOrder) best = cur;
        }
        if (best == entries_.end()) return false;
        if (applyEntry(*best, false)) {
            best->undone = false;
            best->undoneOrder = 0;
            if (report) *report = best->label;
            return true;
        }
        Logger::warning("History", "Skipped invalid redo entry '{}' ({})", best->label, best->category);
        entries_.erase(best);
    }
}

void Manager::clear() {
    entries_.clear();
    openGroup_.reset();
    undoneSeq_ = 0;
}

size_t Manager::undoCount(const Filter& filter) const {
    return static_cast<size_t>(
        std::ranges::count_if(entries_, [&](const Entry& entry) { return !entry.undone && matches(entry, filter); }));
}

size_t Manager::redoCount(const Filter& filter) const {
    return static_cast<size_t>(
        std::ranges::count_if(entries_, [&](const Entry& entry) { return entry.undone && matches(entry, filter); }));
}

std::vector<Summary> Manager::list(const Filter& filter) const {
    std::vector<Summary> out;
    for (const auto& entry : entries_) {
        if (!matches(entry, filter)) continue;
        out.push_back({entry.id, entry.label, entry.category, entry.steps.size(), entry.undone});
    }
    return out;
}

bool Manager::applyEntry(const Entry& entry, bool undoMode) {
    ReplayGuard guard{replaying_};
    size_t applied = 0;
    if (undoMode) {
        for (size_t i = entry.steps.size(); i > 0; --i)
            if (applyStep(entry.steps[i - 1], true)) ++applied;
    } else {
        for (const auto& step : entry.steps)
            if (applyStep(step, false)) ++applied;
    }
    return applied > 0;
}

bool Manager::applyStep(const Step& step, bool undoMode) {
    if (const auto* param = std::get_if<ParamStep>(&step)) return applyParamStep(*nodes_, root_, *param, undoMode);
    if (const auto* move = std::get_if<TreeMoveStep>(&step)) return applyTreeMoveStep(*nodes_, *move, undoMode);
    if (const auto* cell = std::get_if<TableCellStep>(&step))
        return applyTableCellStep(*nodes_, root_, *cell, undoMode);
    if (const auto* custom = std::get_if<CustomStep>(&step)) return applyCustomStep(*nodes_, *custom, undoMode);
    return false;
}

bool Manager::matches(const Entry& entry, const Filter& filter) const {
    if (!nodes_) return false;
    if (filter.category && !filter.category->empty() && entry.category != *filter.category) return false;
    if (!filter.subtree) return true;
    const Lattice::NodeId subtree = *filter.subtree;
    if (!nodes_->registry.get(subtree)) return false;
    const auto under = [&](Lattice::NodeId id) {
        return id != Lattice::InvalidNodeId && nodes_->registry.get(id) && nodes_->ops.isUnder(id, subtree);
    };
    for (const auto& step : entry.steps) {
        if (const auto* param = std::get_if<ParamStep>(&step)) {
            if (under(resolveParamOwner(*nodes_, root_, *param))) return true;
        } else if (const auto* move = std::get_if<TreeMoveStep>(&step)) {
            if (under(move->node) || under(move->oldParent) || under(move->newParent)) return true;
        } else if (const auto* cell = std::get_if<TableCellStep>(&step)) {
            if (under(resolveTableNode(*nodes_, root_, *cell))) return true;
        } else if (const auto* custom = std::get_if<CustomStep>(&step)) {
            if (under(custom->owner)) return true;
        }
    }
    return false;
}

} // namespace History
