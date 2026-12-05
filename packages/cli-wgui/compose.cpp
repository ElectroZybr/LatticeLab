#include <Lattice/Composition.hpp>
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/TreeView.hpp>

#include <array>
#include <string>
#include <string_view>

namespace {

struct Launcher {};

bool isPackageNode(const Lattice::TreeNodeInfo& info, std::string_view package) {
    return info.state == Lattice::NodeState::Active && (info.type == package || info.name == package);
}

std::string findCliSocket(Lattice::NodeSystem& runtime, Lattice::NodeId root) {
    const Lattice::TreeView tree{runtime};
    const ExportsView exports{runtime};
    for (const auto child : tree.children(root)) {
        const auto info = tree.info(child);
        if (!isPackageNode(info, "CLI")) continue;
        const auto id = runtime.exports.find(child, "socket");
        if (id == Lattice::InvalidExportId) return {};
        const auto val = exports.value(id);
        return val && val->is<std::string>() ? val->require<std::string>() : std::string{};
    }
    return {};
}

Lattice::ExportId findTerminalOpenAction(Lattice::NodeSystem& runtime, Lattice::NodeId root) {
    const Lattice::TreeView tree{runtime};
    const ExportsView exports{runtime};
    for (const auto child : tree.children(root)) {
        const auto info = tree.info(child);
        if (!isPackageNode(info, "Wgui")) continue;
        for (const auto sub : tree.children(child)) {
            const auto subInfo = tree.info(sub);
            if (subInfo.state != Lattice::NodeState::Active || subInfo.name != "catalog") continue;
            for (const auto viewId : tree.children(sub)) {
                const auto viewInfo = tree.info(viewId);
                if (viewInfo.state != Lattice::NodeState::Active) continue;
                const auto kindId = runtime.exports.find(viewId, "kind");
                const auto kindVal = kindId != Lattice::InvalidExportId ? exports.value(kindId) : std::nullopt;
                if (kindVal && kindVal->is<std::string>() && kindVal->require<std::string>() == "terminal")
                    return runtime.exports.find(viewId, "open");
            }
        }
    }
    return Lattice::InvalidExportId;
}

}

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

extern "C" void compose(NodeBuild root) {
    auto launcher = root.construct<Launcher>();
    auto& runtime = *launcher.runtime();
    const auto selfId = root.id();

    root.action<std::string, std::string, std::string>(
        "open",
        [&runtime, selfId](Lattice::ActionContext& context, const std::string& path, const std::string& group,
                           const std::string& window) {
            const Lattice::TreeView tree{runtime};
            const ExportsView exports{runtime};
            const auto rootId = tree.root(selfId);

            const std::string socket = findCliSocket(runtime, rootId);
            if (socket.empty()) throw Lattice::Exception<Launcher>("CLI attach socket is not available");

            const auto terminalOpen = findTerminalOpenAction(runtime, rootId);
            if (terminalOpen == Lattice::InvalidExportId)
                throw Lattice::Exception<Launcher>("Terminal-wgui launcher action is not available");

            const std::string targetPath = path.empty() ? std::string("/") : path;
            Lattice::Array args{Lattice::Value{"--path"}, Lattice::Value{targetPath}, Lattice::Value{"--socket"},
                                Lattice::Value{socket}};
            const std::string title = "CLI: " + targetPath;

            Lattice::ActionContext call;
            const auto resolved = exports.resolveExport(terminalOpen);
            const std::array<Lattice::Value, 6> invokeArgs{
                Lattice::Value{"lcli"}, Lattice::Value{std::move(args)}, Lattice::Value{std::string{}},
                Lattice::Value{title},  Lattice::Value{group},           Lattice::Value{window}};
            resolved.invoke(resolved.object, call, invokeArgs);
            for (const auto& item : call.output()) {
                if (const auto* val = std::get_if<Lattice::Value>(&item); val && val->is<std::string>()) {
                    context.emit(*val);
                    break;
                }
            }
        },
        {"path", "group", "window"});
}
