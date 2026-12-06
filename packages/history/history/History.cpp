#include "History.hpp"

#include <algorithm>
#include <format>
#include <utility>
#include <variant>

#include <Lattice/kernel/Mutations.hpp>
#include <Lattice/kernel/NodeViews.hpp>
#include <lattice-logger/Logger.hpp>

namespace History {

namespace detail {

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
    std::string coalesceKey;
    std::vector<Step> steps;
    bool undone = false;
    uint64_t undoneOrder = 0;
};

struct OpenGroup {
    std::string label;
    std::string category;
    std::string coalesceKey;
    std::vector<Step> steps;
    std::vector<size_t> savepoints;
};

} // namespace detail

namespace {

template<class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

struct ReplayGuard {
    bool& flag;
    explicit ReplayGuard(bool& target) noexcept : flag(target) { flag = true; }
    ~ReplayGuard() { flag = false; }
};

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

std::string pathSegment(const Lattice::NodeSystem& nodes, Lattice::NodeId id) {
    const auto& node = nodes.registry.require(id);
    if (node.type() == Lattice::InvalidBlueprintId) return node.name;
    const auto type = nodes.blueprints.require(node.type()).shortName();
    return node.name.empty() ? type : std::format("{}:{}", type, node.name);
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

Lattice::ExportId resolveParamExport(const Lattice::NodeSystem& nodes, Lattice::NodeId root,
                                     const detail::ParamStep& step) {
    if (isAlive(nodes, step.m.owner, step.m.ownerGeneration)) {
        const auto* entry = nodes.exports.get(step.m.id);
        if (entry && entry->owner == step.m.owner && entry->name == step.m.exportName &&
            entry->kind == Lattice::ExportKind::Param)
            return step.m.id;
    }
    const auto owner = resolveNode(nodes, root, step.m.owner, step.m.ownerGeneration, step.fallbackPath);
    return owner == Lattice::InvalidNodeId ? Lattice::InvalidExportId : nodes.exports.find(owner, step.m.exportName);
}

bool sameParamTarget(const detail::ParamStep& a, const detail::ParamStep& b) {
    if (a.m.owner == b.m.owner && a.m.ownerGeneration == b.m.ownerGeneration && a.m.exportName == b.m.exportName)
        return true;
    return !a.fallbackPath.empty() && a.fallbackPath == b.fallbackPath && a.m.exportName == b.m.exportName;
}

bool sameTableCellTarget(const detail::TableCellStep& a, const detail::TableCellStep& b) {
    if (a.m.row != b.m.row || a.m.column != b.m.column) return false;
    if (a.m.node == b.m.node && a.m.generation == b.m.generation) return true;
    return !a.fallbackPath.empty() && a.fallbackPath == b.fallbackPath;
}

template<typename T>
void mergeTrailing(std::vector<detail::Step>& steps, size_t floor, T incoming, auto sameTargetFn, auto mergeIntoFn,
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

void appendStep(std::vector<detail::Step>& steps, size_t floor, detail::Step step) {
    if (auto* param = std::get_if<detail::ParamStep>(&step)) {
        mergeTrailing<detail::ParamStep>(
            steps, floor, std::move(*param), sameParamTarget,
            [](detail::ParamStep& dst, detail::ParamStep src) {
                auto rangeAfter =
                    src.m.rangeChanged ? std::move(src.m.after.rangeOverride) : std::move(dst.m.after.rangeOverride);
                dst.m.after = std::move(src.m.after);
                dst.m.after.rangeOverride = std::move(rangeAfter);
                dst.m.rangeChanged = dst.m.rangeChanged || src.m.rangeChanged;
                dst.m.linkChanged = dst.m.linkChanged || src.m.linkChanged;
            },
            [](const detail::ParamStep& s) { return snapshotsEqual(s.m.before, s.m.after); });
        return;
    }
    if (auto* cell = std::get_if<detail::TableCellStep>(&step)) {
        mergeTrailing<detail::TableCellStep>(
            steps, floor, std::move(*cell), sameTableCellTarget,
            [](detail::TableCellStep& dst, detail::TableCellStep src) { dst.m.after = std::move(src.m.after); },
            [](const detail::TableCellStep& s) { return valuesEqual(s.m.before, s.m.after); });
        return;
    }
    steps.push_back(std::move(step));
}

bool sameTarget(const detail::Step& a, const detail::Step& b) {
    if (a.index() != b.index()) return false;
    return std::visit(
        Overloaded{
            [&](const detail::ParamStep& pa) { return sameParamTarget(pa, std::get<detail::ParamStep>(b)); },
            [&](const Lattice::TreeMoveMutation& ma) {
                const auto& mb = std::get<Lattice::TreeMoveMutation>(b);
                return ma.node == mb.node && ma.generation == mb.generation;
            },
            [&](const detail::TableCellStep& ta) {
                return sameTableCellTarget(ta, std::get<detail::TableCellStep>(b));
            },
            [](const Lattice::CustomMutation&) { return false; },
        },
        a);
}

bool stepsOverlap(const std::vector<detail::Step>& a, const std::vector<detail::Step>& b) {
    return std::ranges::any_of(a, [&](const detail::Step& sa) {
        return std::ranges::any_of(b, [&](const detail::Step& sb) { return sameTarget(sa, sb); });
    });
}

detail::ParamStep makeParamStep(const Lattice::NodeSystem& nodes, Lattice::NodeId root, Lattice::ParamMutation param) {
    auto path = captureNodePath(nodes, root, param.owner);
    param.before = cloneSnapshot(param.before);
    param.after = cloneSnapshot(param.after);
    return {std::move(param), std::move(path)};
}

detail::TableCellStep makeTableCellStep(const Lattice::NodeSystem& nodes, Lattice::NodeId root,
                                        Lattice::TableCellMutation cell) {
    auto path = captureNodePath(nodes, root, cell.node);
    cell.before = cloneValue(cell.before);
    cell.after = cloneValue(cell.after);
    return {std::move(cell), std::move(path)};
}

bool applyParamStep(Lattice::NodeSystem& nodes, Lattice::NodeId root, const detail::ParamStep& param, bool undoMode) {
    const Lattice::ExportId target = resolveParamExport(nodes, root, param);
    if (target == Lattice::InvalidExportId) {
        Logger::warning("History", "Export '{}' on '{}' is no longer available", param.m.exportName,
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
        Logger::warning("History", "Failed to apply '{}': {}", param.m.exportName, result.rejection().message);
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

bool applyTableCellStep(Lattice::NodeSystem& nodes, Lattice::NodeId root, const detail::TableCellStep& cell,
                        bool undoMode) {
    const Lattice::NodeId node = resolveNode(nodes, root, cell.m.node, cell.m.generation, cell.fallbackPath);
    if (node == Lattice::InvalidNodeId) {
        Logger::warning("History", "Table node '{}' is no longer available", cell.fallbackPath);
        return false;
    }
    const Lattice::ExportId setAction = nodes.exports.find(node, "set");
    if (setAction == Lattice::InvalidExportId) {
        Logger::warning("History", "Table node '{}' has no 'set' action", cell.fallbackPath);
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
        Logger::warning("History", "Failed to apply table cell {}[{}]: {}", cell.m.column, cell.m.row, error.what());
        return false;
    }
}

bool applyCustomStep(const Lattice::NodeSystem& nodes, const Lattice::CustomMutation& custom, bool undoMode) {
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

bool applyStep(Lattice::NodeSystem& nodes, Lattice::NodeId root, const detail::Step& step, bool undoMode) {
    return std::visit(Overloaded{
                          [&](const detail::ParamStep& p) { return applyParamStep(nodes, root, p, undoMode); },
                          [&](const Lattice::TreeMoveMutation& m) { return applyTreeMoveStep(nodes, m, undoMode); },
                          [&](const detail::TableCellStep& c) { return applyTableCellStep(nodes, root, c, undoMode); },
                          [&](const Lattice::CustomMutation& c) { return applyCustomStep(nodes, c, undoMode); },
                      },
                      step);
}

} // namespace

struct Manager::Impl {
    int64_t& limit;
    Lattice::NodeSystem* nodes = nullptr;
    Lattice::NodeId root = Lattice::InvalidNodeId;
    uint64_t observer = 0;
    bool replaying = false;
    uint64_t nextId = 1;
    uint64_t undoneSeq = 0;
    std::vector<detail::Entry> entries;
    std::optional<detail::OpenGroup> openGroup;

    explicit Impl(int64_t& limitRef) : limit(limitRef) {}
    ~Impl() {
        if (nodes && observer != 0) nodes->mutations.unobserve(observer);
    }

    void attach(Lattice::NodeSystem& nextNodes, Lattice::NodeId nextRoot) {
        if (nodes && observer != 0) nodes->mutations.unobserve(observer);
        nodes = &nextNodes;
        root = nextRoot;
        observer = nodes->mutations.observe([this](const Lattice::MutationEvent& event) { onMutation(event); });
    }

    void onMutation(const Lattice::MutationEvent& event) {
        if (replaying) return;
        std::visit(Overloaded{
                       [this](const Lattice::GroupBegin& begin) {
                           if (!openGroup)
                               openGroup = detail::OpenGroup{begin.label, begin.category, begin.coalesceKey, {}, {0}};
                           else
                               openGroup->savepoints.push_back(openGroup->steps.size());
                       },
                       [this](const Lattice::GroupCommit&) {
                           if (!openGroup) return;
                           if (openGroup->savepoints.size() > 1)
                               openGroup->savepoints.pop_back();
                           else
                               commitOpenGroup();
                       },
                       [this](const Lattice::GroupCancel&) {
                           if (openGroup) cancelOpenGroup();
                       },
                       [this](const Lattice::ParamMutation& p) {
                           if (!snapshotsEqual(p.before, p.after))
                               pushStep(makeParamStep(*nodes, root, p), p.exportName, "param");
                       },
                       [this](const Lattice::TreeMoveMutation& m) { pushStep(m, "move", "tree"); },
                       [this](const Lattice::TableCellMutation& c) {
                           if (!valuesEqual(c.before, c.after))
                               pushStep(makeTableCellStep(*nodes, root, c), c.column, "table");
                       },
                       [this](const Lattice::CustomMutation& c) {
                           auto copy = c;
                           if (copy.category.empty()) copy.category = "action";
                           if (copy.label.empty()) copy.label = copy.category;
                           auto label = copy.label;
                           auto category = copy.category;
                           pushStep(std::move(copy), std::move(label), std::move(category));
                       },
                   },
                   event);
    }

    void pushStep(detail::Step step, std::string defaultLabel, std::string defaultCategory) {
        if (openGroup) {
            if (openGroup->category.empty()) openGroup->category = std::move(defaultCategory);
            if (openGroup->label.empty()) openGroup->label = std::move(defaultLabel);
            const size_t floor = openGroup->savepoints.empty() ? 0 : openGroup->savepoints.back();
            appendStep(openGroup->steps, floor, std::move(step));
            return;
        }
        appendEntry({nextId++, std::move(defaultLabel), std::move(defaultCategory), {}, {std::move(step)}});
    }

    void commitOpenGroup() {
        auto group = std::move(*openGroup);
        openGroup.reset();
        if (group.steps.empty()) return;
        appendEntry({nextId++, group.label.empty() ? "group" : std::move(group.label),
                     group.category.empty() ? "param" : std::move(group.category), std::move(group.coalesceKey),
                     std::move(group.steps)});
    }

    void cancelOpenGroup() {
        const size_t floor = openGroup->savepoints.empty() ? 0 : openGroup->savepoints.back();
        {
            ReplayGuard guard{replaying};
            for (size_t i = openGroup->steps.size(); i > floor; --i)
                (void)applyStep(*nodes, root, openGroup->steps[i - 1], true);
        }
        openGroup->steps.resize(floor);
        if (!openGroup->savepoints.empty()) openGroup->savepoints.pop_back();
        if (openGroup->savepoints.empty()) openGroup.reset();
    }

    void appendEntry(detail::Entry entry) {
        std::erase_if(entries, [&](const detail::Entry& existing) {
            return existing.undone &&
                   (existing.category == entry.category || stepsOverlap(existing.steps, entry.steps));
        });
        if (!entry.coalesceKey.empty()) {
            for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
                if (it->undone) continue;
                if (it->coalesceKey == entry.coalesceKey && it->category == entry.category) {
                    for (auto& step : entry.steps) appendStep(it->steps, 0, std::move(step));
                    if (it->steps.empty()) entries.erase(std::prev(it.base()));
                    return;
                }
                break;
            }
        }
        entries.push_back(std::move(entry));
        trimLimit();
    }

    void trimLimit() {
        const size_t cap = limit < 0 ? 0 : static_cast<size_t>(limit);
        if (entries.size() > cap)
            entries.erase(entries.begin(), entries.begin() + static_cast<ptrdiff_t>(entries.size() - cap));
    }

    bool replay(bool undoMode, const Filter& filter, std::string* report) {
        if (!nodes) return false;
        while (true) {
            auto target = entries.end();
            if (undoMode) {
                for (auto cur = entries.rbegin(); cur != entries.rend(); ++cur) {
                    if (!cur->undone && matches(*cur, filter)) {
                        target = std::prev(cur.base());
                        break;
                    }
                }
            } else {
                for (auto cur = entries.begin(); cur != entries.end(); ++cur) {
                    if (cur->undone && matches(*cur, filter) &&
                        (target == entries.end() || cur->undoneOrder > target->undoneOrder))
                        target = cur;
                }
            }
            if (target == entries.end()) return false;
            if (applyEntry(*target, undoMode)) {
                target->undone = undoMode;
                target->undoneOrder = undoMode ? ++undoneSeq : 0;
                if (report) *report = target->label;
                return true;
            }
            Logger::warning("History", "Skipped invalid {} entry '{}' ({})", undoMode ? "undo" : "redo", target->label,
                            target->category);
            entries.erase(target);
        }
    }

    bool applyEntry(const detail::Entry& entry, bool undoMode) {
        ReplayGuard guard{replaying};
        size_t applied = 0;
        if (undoMode) {
            for (size_t i = entry.steps.size(); i > 0; --i)
                if (applyStep(*nodes, root, entry.steps[i - 1], true)) ++applied;
        } else {
            for (const auto& step : entry.steps)
                if (applyStep(*nodes, root, step, false)) ++applied;
        }
        return applied > 0;
    }

    size_t count(bool undone, const Filter& filter) const {
        return static_cast<size_t>(std::ranges::count_if(
            entries, [&](const detail::Entry& entry) { return entry.undone == undone && matches(entry, filter); }));
    }

    bool matches(const detail::Entry& entry, const Filter& filter) const {
        if (!nodes) return false;
        if (filter.category && !filter.category->empty() && entry.category != *filter.category) return false;
        if (!filter.subtree) return true;
        const Lattice::NodeId subtree = *filter.subtree;
        if (!nodes->registry.get(subtree)) return false;
        const auto under = [&](Lattice::NodeId id) {
            return id != Lattice::InvalidNodeId && nodes->registry.get(id) && nodes->ops.isUnder(id, subtree);
        };
        return std::ranges::any_of(entry.steps, [&](const detail::Step& step) {
            return std::visit(Overloaded{
                                  [&](const detail::ParamStep& p) {
                                      return under(
                                          resolveNode(*nodes, root, p.m.owner, p.m.ownerGeneration, p.fallbackPath));
                                  },
                                  [&](const Lattice::TreeMoveMutation& m) {
                                      return under(m.node) || under(m.oldParent) || under(m.newParent);
                                  },
                                  [&](const detail::TableCellStep& c) {
                                      return under(resolveNode(*nodes, root, c.m.node, c.m.generation, c.fallbackPath));
                                  },
                                  [&](const Lattice::CustomMutation& c) { return under(c.owner); },
                              },
                              step);
        });
    }
};

Manager::Manager() : impl_(std::make_unique<Impl>(limit)) {}

Manager::Manager(Lattice::NodeSystem& nodes, Lattice::NodeId root) : Manager() { attach(nodes, root); }

Manager::~Manager() = default;

void Manager::attach(Lattice::NodeSystem& nodes, Lattice::NodeId root) { impl_->attach(nodes, root); }

Lattice::ParamResult Manager::setLimit(int64_t next) {
    if (next < 0) return Lattice::reject(Lattice::ParamError::Range, "limit must be non-negative");
    limit = next;
    impl_->trimLimit();
    return {};
}

bool Manager::undo(const Filter& filter, std::string* report) { return impl_->replay(true, filter, report); }

bool Manager::redo(const Filter& filter, std::string* report) { return impl_->replay(false, filter, report); }

void Manager::clear() {
    impl_->entries.clear();
    impl_->openGroup.reset();
    impl_->undoneSeq = 0;
}

size_t Manager::undoCount(const Filter& filter) const { return impl_->count(false, filter); }

size_t Manager::redoCount(const Filter& filter) const { return impl_->count(true, filter); }

std::vector<Summary> Manager::list(const Filter& filter) const {
    std::vector<Summary> out;
    for (const auto& entry : impl_->entries) {
        if (impl_->matches(entry, filter))
            out.push_back({entry.id, entry.label, entry.category, entry.steps.size(), entry.undone});
    }
    return out;
}

} // namespace History
