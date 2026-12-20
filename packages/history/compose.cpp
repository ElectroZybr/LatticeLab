#include <Lattice/Composition.hpp>

#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "history/History.hpp"
#include "history/Stack.hpp"

extern "C" constinit const Lattice::Package lattice_package{
    .id = "History",
    .name = "History",
    .description = "Domain-scoped undo/redo stacks with cursor navigation and explicit tables",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 2, 0},
};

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
    stack->attach({node.tree(), node.exports(), node.treeControl(), node.mutations()}, node.tree().root(node.id()),
                  std::string(node.name()));

    stack.param("limit", &History::Stack::limit).setter(&History::Stack::setLimit).unit("count");
    stack.param("cursor", [](const History::Stack& self) { return static_cast<int64_t>(self.cursor()); }).unit("count");
    stack.param("undoCount", [](const History::Stack& self) { return static_cast<int64_t>(self.undoCount()); })
        .unit("count");
    stack.param("redoCount", [](const History::Stack& self) { return static_cast<int64_t>(self.redoCount()); })
        .unit("count");

    stack.table("entries", &History::Stack::entries)
        .stamp(&History::Stack::stamp)
        .column("id", [](const History::detail::Entry& e) { return static_cast<int64_t>(e.id); })
        .column("state",
                [](const History::detail::Entry& e) -> std::string_view { return e.undone ? "undone" : "applied"; })
        .column("category", &History::detail::Entry::category)
        .column("target", &History::detail::Entry::target)
        .column("label", &History::detail::Entry::label)
        .column("steps", [](const History::detail::Entry& e) { return static_cast<int64_t>(e.steps.size()); });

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
    return stack;
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) { pkg.impl<History::Stack, composeStack>("UndoStack"); }

extern "C" void compose(Lattice::NodeBuild root) {
    auto manager = root.construct<History::Manager>();
    manager->attach({root.tree(), root.exports(), root.treeControl(), root.mutations()}, root.tree().root(root.id()),
                    root.id());
    manager.onMaintain(&History::Manager::maintain);
    root.compose("History::UndoStack", "default");

    manager.param("limit", &History::Manager::limit).setter(&History::Manager::setLimit).unit("count");
    manager.param("active", &History::Manager::activeStack);
    manager.param("undoCount", [](const History::Manager& self) { return static_cast<int64_t>(self.undoCount()); })
        .unit("count");
    manager.param("redoCount", [](const History::Manager& self) { return static_cast<int64_t>(self.redoCount()); })
        .unit("count");
    manager.param("stacks", [](const History::Manager& self) { return static_cast<int64_t>(self.stackCount()); })
        .unit("count");

    manager.action("select",
                   [](History::Manager& self, ActionContext&, const std::string& stack) { self.selectStack(stack); },
                   {"stack"});
    manager.action("add",
                   [](History::Manager& self, ActionContext& ctx, const std::string& name) {
                       ctx.emit(Value{static_cast<int64_t>(self.addStack(name))});
                   },
                   {"name"});
    manager.action("remove", &History::Manager::removeStack, {"name"});
    manager.action("clear",
                   [](History::Manager& self, ActionContext&, std::optional<std::string> stack) {
                       self.clear(stack ? std::string_view{*stack} : std::string_view{});
                   },
                   {"stack"});

    root.action("undo",
                [self = manager.get()](ActionContext& ctx, std::optional<std::string> stack) {
                    std::string report;
                    const std::string_view target = stack ? std::string_view{*stack} : std::string_view{};
                    emitReplayResult(ctx, self->undo(target, &report), true, report);
                },
                {"stack"})
        .global();
    root.action("redo",
                [self = manager.get()](ActionContext& ctx, std::optional<std::string> stack) {
                    std::string report;
                    const std::string_view target = stack ? std::string_view{*stack} : std::string_view{};
                    emitReplayResult(ctx, self->redo(target, &report), false, report);
                },
                {"stack"})
        .global();
    root.action("history",
                [self = manager.get()](ActionContext& ctx, std::optional<std::string> stack) {
                    emitHistory(ctx, *self, stack ? std::string_view{*stack} : std::string_view{});
                },
                {"stack"})
        .global();
}

extern "C" void configure(Lattice::NodeConfigure root) {
    if (auto manager = root.self<History::Manager>()) manager->setStacks(root.children<History::Stack>());
}
