#include <Lattice/Composition.hpp>
#include <Lattice/kernel/MetaAccess.hpp>

#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "history/History.hpp"
#include "history/Stack.hpp"

namespace {
using namespace Lattice;

void emitReplayResult(ActionContext& context, bool ok, bool undoMode, const std::string& report) {
    const char* verb = undoMode ? "undo" : "redo";
    context.emit(Value{ok ? std::format("{}: {}", verb, report) : std::format("nothing to {}", verb)});
}

void emitHistory(ActionContext& context, const History::Manager& manager, std::string_view stack) {
    const auto entries = manager.list(stack);
    if (entries.empty()) {
        context.emit(Value{std::string{"history is empty"}});
        return;
    }
    for (const auto& entry : entries) {
        const char* state = entry.undone ? "undone" : "applied";
        if (entry.target.empty()) {
            context.emit(Value{std::format("{} [{}] {} ({} steps)", state, entry.category, entry.label, entry.steps)});
        } else {
            context.emit(Value{std::format("{} [{}] {} @ {} ({} steps)", state, entry.category, entry.label,
                                           entry.target, entry.steps)});
        }
    }
}

auto composeStack(NodeBuild& node) {
    auto stack = node.construct<History::Stack>();
    stack->attach(Lattice::Meta::system(node), node.tree().root(node.id()), std::string(node.name()));

    stack.param("limit", &History::Stack::limit, &History::Stack::setLimit).unit("count");
    stack.param("cursor", [](const History::Stack& self) { return static_cast<int64_t>(self.cursor()); }).unit("count");
    stack.param("undoCount", [](const History::Stack& self) { return static_cast<int64_t>(self.undoCount()); })
        .unit("count");
    stack.param("redoCount", [](const History::Stack& self) { return static_cast<int64_t>(self.redoCount()); })
        .unit("count");

    stack.action("undo", [](History::Stack& self, ActionContext& ctx) {
        std::string report;
        emitReplayResult(ctx, self.undo(&report), true, report);
    });
    stack.action("redo", [](History::Stack& self, ActionContext& ctx) {
        std::string report;
        emitReplayResult(ctx, self.redo(&report), false, report);
    });
    stack.action("jump", &History::Stack::jump, {"cursor"});
    stack.action("clear", &History::Stack::clear);
    Lattice::exportTable(stack, stack->table());
    return stack;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<History::Stack, composeStack>("UndoStack"),
};

} // namespace

extern "C" constinit const Lattice::Package lattice_package{
    .id = "History",
    .name = "History",
    .description = "Domain-scoped undo/redo stacks with cursor navigation and explicit tables",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 2, 0},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    auto manager = root.construct<History::Manager>();
    manager->attach(Lattice::Meta::system(root), root.tree().root(root.id()), root.id());
    manager.onMaintain(&History::Manager::maintain);
    root.compose("History::UndoStack", "default");

    manager.param("limit", &History::Manager::limit, &History::Manager::setLimit).unit("count");
    manager.param("active", &History::Manager::activeStack);
    manager.param("undoCount", [](const History::Manager& self) { return static_cast<int64_t>(self.undoCount()); })
        .unit("count");
    manager.param("redoCount", [](const History::Manager& self) { return static_cast<int64_t>(self.redoCount()); })
        .unit("count");
    manager.param("stacks", [](const History::Manager& self) { return static_cast<int64_t>(self.stackCount()); })
        .unit("count");

    manager.action<std::string>(
        "select", [](History::Manager& self, ActionContext&, const std::string& stack) { self.selectStack(stack); },
        {"stack"});
    manager.action<std::string>("add",
                                [](History::Manager& self, ActionContext& ctx, const std::string& name) {
                                    ctx.emit(Value{static_cast<int64_t>(self.addStack(name))});
                                },
                                {"name"});
    manager.action("remove", &History::Manager::removeStack, {"name"});
    manager.action<std::optional<std::string>>(
        "clear",
        [](History::Manager& self, ActionContext&, std::optional<std::string> stack) {
            self.clear(stack ? std::string_view{*stack} : std::string_view{});
        },
        {"stack"});

    root.globalAction<std::optional<std::string>>(
        "undo",
        [self = manager.get()](ActionContext& ctx, std::optional<std::string> stack) {
            std::string report;
            const std::string_view target = stack ? std::string_view{*stack} : std::string_view{};
            emitReplayResult(ctx, self->undo(target, &report), true, report);
        },
        {"stack"});
    root.globalAction<std::optional<std::string>>(
        "redo",
        [self = manager.get()](ActionContext& ctx, std::optional<std::string> stack) {
            std::string report;
            const std::string_view target = stack ? std::string_view{*stack} : std::string_view{};
            emitReplayResult(ctx, self->redo(target, &report), false, report);
        },
        {"stack"});
    root.globalAction<std::optional<std::string>>(
        "history",
        [self = manager.get()](ActionContext& ctx, std::optional<std::string> stack) {
            emitHistory(ctx, *self, stack ? std::string_view{*stack} : std::string_view{});
        },
        {"stack"});
}

extern "C" void configure(NodeConfigure root) {
    if (auto manager = root.self<History::Manager>()) manager->setStacks(root.children<History::Stack>());
}
