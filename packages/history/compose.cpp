#include <Lattice/Composition.hpp>

#include <charconv>
#include <format>
#include <optional>
#include <string>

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

    manager.param("limit", &History::Manager::limit, &History::Manager::setLimit);
    nodes.exports.accessor<int64_t>(
        root.id(), "undoCount", [self = manager.get()] { return static_cast<int64_t>(self->undoCount()); },
        [](const int64_t&) { return reject(ParamError::Invalid, "undoCount is read-only"); });
    nodes.exports.accessor<int64_t>(
        root.id(), "redoCount", [self = manager.get()] { return static_cast<int64_t>(self->redoCount()); },
        [](const int64_t&) { return reject(ParamError::Invalid, "redoCount is read-only"); });
    manager.action("clear", &History::Manager::clear);

    root.globalAction<std::optional<std::string>, std::optional<int64_t>>(
        "undo",
        [self = manager.get(), &nodes](ActionContext& context, std::optional<std::string> filter,
                                       std::optional<int64_t> node) {
            std::string report;
            if (self->undo(parseFilter(nodes, filter, node), &report))
                context.emit(Value{std::format("undo: {}", report)});
            else
                context.emit(Value{std::string{"nothing to undo"}});
        },
        {"filter", "node"});

    root.globalAction<std::optional<std::string>, std::optional<int64_t>>(
        "redo",
        [self = manager.get(), &nodes](ActionContext& context, std::optional<std::string> filter,
                                       std::optional<int64_t> node) {
            std::string report;
            if (self->redo(parseFilter(nodes, filter, node), &report))
                context.emit(Value{std::format("redo: {}", report)});
            else
                context.emit(Value{std::string{"nothing to redo"}});
        },
        {"filter", "node"});

    root.globalAction<std::optional<std::string>, std::optional<int64_t>>(
        "history",
        [self = manager.get(), &nodes](ActionContext& context, std::optional<std::string> filter,
                                       std::optional<int64_t> node) {
            const auto entries = self->list(parseFilter(nodes, filter, node));
            if (entries.empty()) {
                context.emit(Value{std::string{"history is empty"}});
                return;
            }
            for (const auto& entry : entries) {
                context.emit(Value{std::format("{} [{}] {} ({} steps)", entry.undone ? "undone" : "applied",
                                               entry.category, entry.label, entry.steps)});
            }
        },
        {"filter", "node"});
}
