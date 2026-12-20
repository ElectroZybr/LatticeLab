#include "History.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>

#include <Lattice/kernel/Mutations.hpp>
#include <lattice-tools/Exception.hpp>

namespace History {
namespace {
using Error = Lattice::Exception<Manager>;

template<class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

std::string_view resolveStackName(std::string_view category) noexcept {
    if (category.empty() || category == "default" || category == "param" || category == "tree" || category == "table")
        return "default";
    return category;
}

} // namespace

struct Manager::Impl {
    int64_t& limit;
    Runtime rt;
    Lattice::NodeId root = Lattice::InvalidNodeId;
    Lattice::NodeId owner = Lattice::InvalidNodeId;
    uint64_t observer = 0;
    bool replaying = false;
    uint64_t nextId = 1;
    std::string activeStack = "default";
    std::vector<Stack*> stacks;
    std::map<std::string, Stack, std::less<>> pending;
    std::optional<detail::OpenGroup> openGroup;

    explicit Impl(int64_t& limitRef) : limit(limitRef) {}

    std::string_view resolvedName(std::string_view stack) const noexcept {
        return stack.empty() ? std::string_view{activeStack} : stack;
    }
    ~Impl() {
        if (rt.mutations && observer != 0) rt.mutations.unobserve(observer);
    }

    void attach(Runtime nextRt, Lattice::NodeId nextRoot, Lattice::NodeId nextOwner) {
        if (rt.mutations && observer != 0) rt.mutations.unobserve(observer);
        rt = std::move(nextRt);
        root = nextRoot;
        owner = nextOwner;
        for (Stack* stack : stacks)
            if (stack) stack->attach(rt, root, stack->name());
        for (auto& [name, stack] : pending) stack.attach(rt, root, name);
        observer = rt.mutations.observe([this](const Lattice::MutationEvent& event) { onMutation(event); });
    }

    Stack* findStack(std::string_view name) const {
        for (Stack* stack : stacks)
            if (stack && stack->name() == name) return stack;
        if (const auto it = pending.find(name); it != pending.end()) return const_cast<Stack*>(&it->second);
        return nullptr;
    }

    Stack& ensureMutableStack(std::string_view name) {
        if (Stack* existing = findStack(name)) return *existing;
        auto [it, inserted] = pending.emplace(std::piecewise_construct, std::forward_as_tuple(std::string{name}),
                                              std::forward_as_tuple());
        it->second.limit = limit;
        it->second.setReplayFlag(&replaying);
        if (rt) it->second.attach(rt, root, std::string{name});
        return it->second;
    }

    void setStacks(std::vector<Stack*> nextStacks) {
        stacks = std::move(nextStacks);
        for (Stack* stack : stacks) {
            if (!stack) continue;
            stack->setReplayFlag(&replaying);
            if (const auto it = pending.find(stack->name()); it != pending.end()) {
                stack->adopt(std::move(it->second));
                pending.erase(it);
            }
        }
    }

    Lattice::NodeId findChildNode(std::string_view name, bool activeOnly = true) const {
        if (!rt || owner == Lattice::InvalidNodeId || !rt.tree.contains(owner)) return Lattice::InvalidNodeId;
        for (const Lattice::NodeId child : rt.tree.children(owner)) {
            const auto info = rt.tree.info(child);
            if (info.name == name && (!activeOnly || info.state == Lattice::NodeState::Active)) return child;
        }
        return Lattice::InvalidNodeId;
    }

    Stack* resolveNodeStack(Lattice::NodeId child) const { return rt.control.resolve<Stack>(child).get(); }

    Lattice::NodeId materializeStack(const std::string& name) {
        const Lattice::NodeId child = rt.control.add(owner, "History::UndoStack", name);
        if (Stack* created = resolveNodeStack(child)) {
            created->setReplayFlag(&replaying);
            created->limit = limit;
            if (const auto it = pending.find(name); it != pending.end()) {
                created->adopt(std::move(it->second));
                pending.erase(it);
            }
            if (std::ranges::find(stacks, created) == stacks.end()) stacks.push_back(created);
        }
        return child;
    }

    void maintain() {
        if (!rt || owner == Lattice::InvalidNodeId || pending.empty()) return;

        std::vector<std::string> names;
        names.reserve(pending.size());
        for (const auto& [name, _] : pending) names.push_back(name);
        for (const auto& name : names) {
            if (const Lattice::NodeId existing = findChildNode(name, false); existing != Lattice::InvalidNodeId) {
                if (rt.tree.info(existing).state == Lattice::NodeState::Active) {
                    if (Stack* target = resolveNodeStack(existing)) {
                        target->setReplayFlag(&replaying);
                        target->adopt(std::move(pending.at(name)));
                        pending.erase(name);
                    }
                }
                continue;
            }
            try {
                materializeStack(name);
            } catch (const std::exception&) { break; }
        }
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
                           if (!detail::snapshotsEqual(p.before, p.after))
                               pushStep(detail::makeParamStep(rt, root, p), p.exportName, "param");
                       },
                       [this](const Lattice::TreeMoveMutation& m) { pushStep(m, "move", "tree"); },
                       [this](const Lattice::TableCellMutation& c) {
                           if (!detail::valuesEqual(c.before, c.after))
                               pushStep(detail::makeTableCellStep(rt, root, c), c.column, "table");
                       },
                       [this](const Lattice::CustomMutation& c) {
                           auto copy = c;
                           if (copy.category.empty()) copy.category = "default";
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
            detail::appendStep(openGroup->steps, floor, std::move(step));
            return;
        }
        std::vector<detail::Step> steps;
        steps.push_back(std::move(step));
        recordEntry(std::move(defaultLabel), std::move(defaultCategory), {}, std::move(steps));
    }

    void commitOpenGroup() {
        auto group = std::move(*openGroup);
        openGroup.reset();
        if (group.steps.empty()) return;
        recordEntry(group.label.empty() ? "group" : std::move(group.label),
                    group.category.empty() ? "default" : std::move(group.category), std::move(group.coalesceKey),
                    std::move(group.steps));
    }

    void cancelOpenGroup() {
        const size_t floor = openGroup->savepoints.empty() ? 0 : openGroup->savepoints.back();
        {
            detail::ReplayGuard guard{&replaying};
            for (size_t i = openGroup->steps.size(); i > floor; --i)
                (void)detail::applyStep(rt, root, openGroup->steps[i - 1], true);
        }
        openGroup->steps.resize(floor);
        if (!openGroup->savepoints.empty()) openGroup->savepoints.pop_back();
        if (openGroup->savepoints.empty()) openGroup.reset();
    }

    void recordEntry(std::string label, std::string category, std::string coalesceKey,
                     std::vector<detail::Step> steps) {
        if (!rt) return;
        std::string target = detail::describeEntryTarget(rt, root, steps);
        const std::string_view stackName = resolveStackName(category);
        ensureMutableStack(stackName).push({nextId++, std::move(label), std::move(category), std::move(target),
                                            std::move(coalesceKey), std::move(steps)});
    }
};

Manager::Manager() : impl_(std::make_unique<Impl>(limit)) {}

Manager::Manager(Runtime rt, Lattice::NodeId root, Lattice::NodeId owner) : Manager() {
    attach(std::move(rt), root, owner);
}

Manager::~Manager() = default;

void Manager::attach(Runtime rt, Lattice::NodeId root, Lattice::NodeId owner) {
    impl_->attach(std::move(rt), root, owner);
}

void Manager::setStacks(std::vector<Stack*> stacks) { impl_->setStacks(std::move(stacks)); }

void Manager::maintain() { impl_->maintain(); }

Lattice::ParamResult Manager::setLimit(int64_t next) {
    if (next < 0) return Lattice::reject(Lattice::ParamError::Range, "limit must be non-negative");
    limit = next;
    if (Stack* def = impl_->findStack("default")) return def->setLimit(next);
    return {};
}

Lattice::NodeId Manager::addStack(const std::string& name) {
    if (!impl_->rt) throw Error("History::Manager is not attached");
    if (name.empty()) throw Error("Stack name must not be empty");
    if (impl_->findChildNode(name) != Lattice::InvalidNodeId) throw Error("History stack '{}' already exists", name);
    for (const Stack* stack : impl_->stacks)
        if (stack && stack->name() == name) throw Error("History stack '{}' already exists", name);

    if (impl_->owner != Lattice::InvalidNodeId) {
        try {
            return impl_->materializeStack(name);
        } catch (const std::exception&) {}
    }
    impl_->ensureMutableStack(name);
    return Lattice::InvalidNodeId;
}

void Manager::removeStack(const std::string& name) {
    if (name == "default") throw Error("Cannot remove default history stack");
    if (!impl_->rt) throw Error("History::Manager is not attached");

    bool removed = false;
    if (const Lattice::NodeId child = impl_->findChildNode(name); child != Lattice::InvalidNodeId) {
        std::erase_if(impl_->stacks, [&](const Stack* s) { return s && s->name() == name; });
        impl_->rt.control.remove(child);
        removed = true;
    }
    if (impl_->pending.erase(name) > 0) removed = true;
    if (!removed) throw Error("History stack '{}' not found", name);
    if (impl_->activeStack == name) impl_->activeStack = "default";
}

void Manager::selectStack(std::string_view name) {
    impl_->activeStack = name.empty() ? std::string{"default"} : std::string{name};
}

const std::string& Manager::activeStack() const { return impl_->activeStack; }

bool Manager::undo(std::string_view stack, std::string* report) {
    Stack* target = findStack(stack);
    return target && target->undo(report);
}

bool Manager::redo(std::string_view stack, std::string* report) {
    Stack* target = findStack(stack);
    return target && target->redo(report);
}

void Manager::jump(int64_t targetCursor, std::string_view stack) {
    const std::string_view resolved = impl_->resolvedName(stack);
    Stack* target = impl_->findStack(resolved);
    if (!target) throw Error("History stack '{}' not found", resolved);
    target->jump(targetCursor);
}

void Manager::clear(std::string_view stack) {
    if (stack.empty()) {
        impl_->openGroup.reset();
        for (Stack* item : impl_->stacks)
            if (item) item->clear();
        for (auto& [_, item] : impl_->pending) item.clear();
        return;
    }
    if (Stack* target = impl_->findStack(stack)) target->clear();
}

size_t Manager::undoCount(std::string_view stack) const {
    const Stack* target = findStack(stack);
    return target ? target->undoCount() : 0;
}

size_t Manager::redoCount(std::string_view stack) const {
    const Stack* target = findStack(stack);
    return target ? target->redoCount() : 0;
}

size_t Manager::stackCount() const { return stackNames().size(); }

std::vector<std::string> Manager::stackNames() const {
    std::set<std::string> names;
    for (const Stack* stack : impl_->stacks)
        if (stack) names.insert(stack->name());
    for (const auto& [name, _] : impl_->pending) names.insert(name);
    return {names.begin(), names.end()};
}

std::vector<Summary> Manager::list(std::string_view stack) const {
    const Stack* target = findStack(stack);
    return target ? target->list() : std::vector<Summary>{};
}

const Stack* Manager::findStack(std::string_view name) const { return impl_->findStack(impl_->resolvedName(name)); }

Stack* Manager::findStack(std::string_view name) { return impl_->findStack(impl_->resolvedName(name)); }

} // namespace History
