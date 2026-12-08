#include <Lattice/Composition.hpp>

#include <charconv>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "history/History.hpp"

namespace {
using Error = Lattice::Exception<History::Manager>;
using namespace Lattice;

History::Filter parseFilter(const NodeSystem& nodes, const std::optional<std::string>& filter,
                            const std::optional<int64_t>& node) {
    History::Filter out;
    if (node) {
        if (*node < 0) throw Error("Invalid subtree node id {}", *node);
        out.subtree = static_cast<NodeId>(*node);
    }
    if (filter && !filter->empty()) {
        if (!out.subtree && filter->front() == '#') {
            NodeId parsed = InvalidNodeId;
            const char* begin = filter->data() + 1;
            const char* end = filter->data() + filter->size();
            const auto [ptr, ec] = std::from_chars(begin, end, parsed);
            if (ec != std::errc{} || ptr != end) throw Error("Invalid node filter '{}'", *filter);
            out.subtree = parsed;
        } else {
            out.category = *filter;
        }
    }
    if (out.subtree && !nodes.registry.get(*out.subtree))
        throw Error("Filter subtree node #{} does not exist", *out.subtree);
    return out;
}

void registerReadOnlyCount(NodeSystem& nodes, NodeId id, std::string_view name, auto getter) {
    const auto exportId = nodes.exports.accessor<int64_t>(
        id, std::string{name}, std::move(getter),
        [msg = std::format("{} is read-only", name)](const int64_t&) { return reject(ParamError::Invalid, msg); });
    nodes.exports.setUnit(exportId, "count");
}

void emitReplay(ActionContext& context, History::Manager& manager, bool undoMode, const History::Filter& filter) {
    std::string report;
    const bool ok = undoMode ? manager.undo(filter, &report) : manager.redo(filter, &report);
    const char* verb = undoMode ? "undo" : "redo";
    context.emit(Value{ok ? std::format("{}: {}", verb, report) : std::format("nothing to {}", verb)});
}

void emitHistory(ActionContext& context, const History::Manager& manager, const History::Filter& filter) {
    const auto entries = manager.list(filter);
    if (entries.empty()) {
        context.emit(Value{std::string{"history is empty"}});
        return;
    }
    for (const auto& entry : entries) {
        context.emit(Value{std::format("{} [{}] {} ({} steps)", entry.undone ? "undone" : "applied", entry.category,
                                       entry.label, entry.steps)});
    }
}

} // namespace

extern "C" constinit const Lattice::Package lattice_package{
    .id = "History",
    .name = "History",
    .description = "Undo/redo journal with category and subtree NodeId filters",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
};

extern "C" void compose(NodeBuild root) {
    auto manager = root.construct<History::Manager>();
    auto& nodes = *manager.runtime();
    manager->attach(nodes, nodes.ops.root(root.id()));

    manager.param("limit", &History::Manager::limit, &History::Manager::setLimit).unit("count");
    registerReadOnlyCount(nodes, root.id(), "undoCount",
                          [self = manager.get()] { return static_cast<int64_t>(self->undoCount()); });
    registerReadOnlyCount(nodes, root.id(), "redoCount",
                          [self = manager.get()] { return static_cast<int64_t>(self->redoCount()); });
    manager.action("clear", &History::Manager::clear);

    const auto bindAction = [&](const char* name, auto fn) {
        root.globalAction<std::optional<std::string>, std::optional<int64_t>>(
            name,
            [&nodes, fn = std::move(fn)](ActionContext& ctx, std::optional<std::string> filter,
                                         std::optional<int64_t> node) { fn(ctx, parseFilter(nodes, filter, node)); },
            {"filter", "node"});
    };
    bindAction("undo", [self = manager.get()](ActionContext& ctx, const History::Filter& f) {
        emitReplay(ctx, *self, true, f);
    });
    bindAction("redo", [self = manager.get()](ActionContext& ctx, const History::Filter& f) {
        emitReplay(ctx, *self, false, f);
    });
    bindAction("history",
               [self = manager.get()](ActionContext& ctx, const History::Filter& f) { emitHistory(ctx, *self, f); });
}
