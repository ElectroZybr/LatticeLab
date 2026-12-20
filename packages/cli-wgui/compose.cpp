#include <Lattice/Composition.hpp>
#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/TreeView.hpp>

#include <array>
#include <string>
#include <string_view>
#include <vector>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "CLI-wgui",
    .name = "CLI panel launchers",
    .description = "Wgui quick-launch actions and panel header buttons for interactive CLI sessions",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "CLI"}, {.id = "Wgui"}, {.id = "Terminal-wgui"}},
};

namespace {

struct Launcher {};

Lattice::ExportId findExport(const Lattice::ExportsView& exports, Lattice::NodeId node, std::string_view name) {
    for (const auto id : exports.owned(node))
        if (exports.name(id) == name) return id;
    return Lattice::InvalidExportId;
}

bool isPackageNode(const Lattice::TreeNodeInfo& info, std::string_view package) {
    return info.state == Lattice::NodeState::Active && (info.type == package || info.name == package);
}

std::string joinPaths(const std::vector<std::string>& paths) {
    std::string out;
    for (size_t i = 0; i < paths.size(); ++i) {
        if (i > 0) out += ", ";
        out += paths[i];
    }
    return out;
}

std::string findCliSocket(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, Lattice::NodeId root) {
    std::vector<std::pair<std::string, std::string>> found;
    for (const auto child : tree.children(root)) {
        const auto info = tree.info(child);
        if (!isPackageNode(info, "CLI")) continue;
        const auto id = findExport(exports, child, "socket");
        if (id == Lattice::InvalidExportId) continue;
        const auto val = exports.value(id);
        if (val && val->is<std::string>() && !val->require<std::string>().empty())
            found.emplace_back(tree.path(child), val->require<std::string>());
    }
    if (found.empty()) return {};
    if (found.size() > 1) {
        std::vector<std::string> candidates;
        for (const auto& [path, _] : found) candidates.push_back(path);
        throw Lattice::Exception<Launcher>("Ambiguous CLI attach socket candidates: {}", joinPaths(candidates));
    }
    return found.front().second;
}

Lattice::ExportId findTerminalOpenAction(const Lattice::TreeView& tree, const Lattice::ExportsView& exports,
                                         Lattice::NodeId root) {
    std::vector<std::pair<std::string, Lattice::ExportId>> found;
    for (const auto child : tree.children(root)) {
        const auto info = tree.info(child);
        if (!isPackageNode(info, "Wgui")) continue;
        for (const auto sub : tree.children(child)) {
            const auto subInfo = tree.info(sub);
            if (subInfo.state != Lattice::NodeState::Active || subInfo.name != "catalog") continue;
            for (const auto viewId : tree.children(sub)) {
                const auto viewInfo = tree.info(viewId);
                if (viewInfo.state != Lattice::NodeState::Active) continue;
                const auto kindId = findExport(exports, viewId, "kind");
                const auto kindVal = kindId != Lattice::InvalidExportId ? exports.value(kindId) : std::nullopt;
                if (kindVal && kindVal->is<std::string>() && kindVal->require<std::string>() == "terminal") {
                    if (const auto openId = findExport(exports, viewId, "open"); openId != Lattice::InvalidExportId)
                        found.emplace_back(tree.path(viewId), openId);
                }
            }
        }
    }
    if (found.empty()) return Lattice::InvalidExportId;
    if (found.size() > 1) {
        std::vector<std::string> candidates;
        for (const auto& [path, _] : found) candidates.push_back(path);
        throw Lattice::Exception<Launcher>("Ambiguous Terminal-wgui launcher candidates: {}", joinPaths(candidates));
    }
    return found.front().second;
}

void openCliTerminal(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, Lattice::NodeId selfId,
                     Lattice::ActionContext& context, const std::string& path, const std::string& group,
                     const std::string& window) {
    const auto rootId = tree.root(selfId);

    const std::string socket = findCliSocket(tree, exports, rootId);
    if (socket.empty()) throw Lattice::Exception<Launcher>("CLI attach socket is not available");

    const auto terminalOpen = findTerminalOpenAction(tree, exports, rootId);
    if (terminalOpen == Lattice::InvalidExportId)
        throw Lattice::Exception<Launcher>("Terminal-wgui launcher action is not available");

    const std::string targetPath = path.empty() ? std::string("/") : path;
    Lattice::Array args{Lattice::Value{"--path"}, Lattice::Value{targetPath}, Lattice::Value{"--socket"},
                        Lattice::Value{socket}};
    const std::string title = "CLI: " + targetPath;

    Lattice::ActionContext call;
    const auto resolved = exports.resolveExport(terminalOpen);
    const std::array<Lattice::Value, 6> invokeArgs{Lattice::Value{"lcli"},        Lattice::Value{std::move(args)},
                                                   Lattice::Value{std::string{}}, Lattice::Value{title},
                                                   Lattice::Value{group},         Lattice::Value{window}};
    resolved.invoke(resolved.object, call, invokeArgs);
    for (const auto& item : call.output()) {
        if (const auto* val = std::get_if<Lattice::Value>(&item); val && val->is<std::string>()) {
            context.emit(*val);
            break;
        }
    }
}

} // namespace

extern "C" void compose(Lattice::NodeBuild root) {
    root.construct<Launcher>();
    const auto tree = root.tree();
    const auto exports = root.exports();
    const auto selfId = root.id();

    root.action("open",
                [tree, exports, selfId](Lattice::ActionContext& context, const std::string& path,
                                        const std::string& group, const std::string& window) {
                    openCliTerminal(tree, exports, selfId, context, path, group, window);
                },
                {"path", "group", "window"});
}
