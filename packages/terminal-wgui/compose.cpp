#include <Lattice/Composition.hpp>
#include <Lattice/kernel/NodeViews.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <array>
#include <terminal-wgui/PtySession.hpp>
#include <wgui/PanelView.hpp>
#include <wgui/TerminalStream.hpp>

namespace {

Lattice::NodeId findWguiRoot(Lattice::NodeSystem& runtime, Lattice::NodeId from) {
    const Lattice::TreeView tree{runtime};
    for (auto node = from; node != Lattice::InvalidNodeId; node = tree.parent(node)) {
        if (runtime.exports.find(node, "open_panel") != Lattice::InvalidExportId) return node;
    }
    return Lattice::InvalidNodeId;
}

Lattice::NodeId findPanelNode(Lattice::NodeSystem& runtime, Lattice::NodeId wguiId, std::string_view panelName) {
    const Lattice::TreeView tree{runtime};
    const auto isType = [](const Lattice::TreeNodeInfo& info, std::string_view type) {
        return info.state == Lattice::NodeState::Active &&
               (info.type == type || info.type.ends_with("::" + std::string(type)));
    };
    for (const auto child : tree.children(wguiId)) {
        const auto info = tree.info(child);
        if (info.name == panelName && isType(info, "Panel")) return child;
        if (!isType(info, "Window")) continue;
        for (const auto group : tree.children(child)) {
            if (!isType(tree.info(group), "Group")) continue;
            for (const auto panel : tree.children(group)) {
                const auto panelInfo = tree.info(panel);
                if (panelInfo.name == panelName && isType(panelInfo, "Panel")) return panel;
            }
        }
    }
    return Lattice::InvalidNodeId;
}

auto composeTerminal(NodeBuild& node) {
    auto view = node.construct<PanelView>(PanelView{WGUI_PANELS, "terminal"});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);

    auto& runtime = *view.runtime();
    const auto selfId = node.id();
    node.action<std::string, Lattice::Value, std::string, std::string, std::string, std::string>(
        "open",
        [&runtime, selfId](Lattice::ActionContext& context, const std::string& command, const Lattice::Value& argsValue,
                           const std::string& cwd, const std::string& title, const std::string& group,
                           const std::string& window) {
            const auto wguiId = findWguiRoot(runtime, selfId);
            if (wguiId == Lattice::InvalidNodeId)
                throw Lattice::Exception<PanelView>("Terminal-wgui is outside a Wgui workspace");
            const ExportsView exports{runtime};
            const auto openId = runtime.exports.find(wguiId, "open_panel");
            if (openId == Lattice::InvalidExportId)
                throw Lattice::Exception<PanelView>("Wgui/open_panel action not found");

            Lattice::ActionContext openCall;
            const auto resolved = exports.resolveExport(openId);
            const std::array<Lattice::Value, 3> openArgs{Lattice::Value{"terminal"}, Lattice::Value{group},
                                                         Lattice::Value{window}};
            resolved.invoke(resolved.object, openCall, openArgs);
            std::string panelName;
            for (const auto& item : openCall.output()) {
                if (const auto* val = std::get_if<Lattice::Value>(&item); val && val->is<std::string>()) {
                    panelName = val->require<std::string>();
                    break;
                }
            }
            if (panelName.empty()) throw Lattice::Exception<PanelView>("Wgui/open_panel returned no panel name");

            const auto panelId = findPanelNode(runtime, wguiId, panelName);
            if (panelId == Lattice::InvalidNodeId)
                throw Lattice::Exception<PanelView>("Panel '{}' was not found after creation", panelName);

            const auto streamApi = runtime.blueprints.find<TerminalStreamAPI>();
            const std::string streamName = "terminal-" + panelName;
            auto streamId = runtime.registry.find(streamName, panelId, streamApi);
            if (streamId == Lattice::InvalidNodeId)
                streamId = runtime.builder.add(panelId, runtime.blueprints.resolve("Terminal-wgui::Pty"), streamName);
            auto* stream = static_cast<TerminalStreamAPI*>(runtime.factory.resolve(streamId, streamApi));
            if (auto* session = dynamic_cast<TerminalWgui::PtySession*>(stream)) {
                session->command = command;
                if (argsValue.is<Lattice::Array>())
                    session->args = argsValue.require<Lattice::Array>();
                else if (argsValue.is<std::string>() && !argsValue.require<std::string>().empty())
                    session->args = {argsValue};
                else
                    session->args.clear();
                session->cwd = cwd;
                session->title = title;
            }
            context.emit(Lattice::Value{panelName});
        },
        {"command", "args", "cwd", "title", "group", "window"});

    node.action<std::string>("restart",
                             [&runtime, selfId](Lattice::ActionContext&, const std::string& panelName) {
                                 if (panelName.empty()) return;
                                 const auto wguiId = findWguiRoot(runtime, selfId);
                                 if (wguiId == Lattice::InvalidNodeId) return;
                                 const auto panelId = findPanelNode(runtime, wguiId, panelName);
                                 if (panelId == Lattice::InvalidNodeId) return;
                                 const auto streamApi = runtime.blueprints.find<TerminalStreamAPI>();
                                 const auto streamId =
                                     runtime.registry.find("terminal-" + panelName, panelId, streamApi);
                                 if (streamId == Lattice::InvalidNodeId) return;
                                 auto* stream =
                                     static_cast<TerminalStreamAPI*>(runtime.factory.resolve(streamId, streamApi));
                                 if (auto* session = dynamic_cast<TerminalWgui::PtySession*>(stream))
                                     session->restart();
                             },
                             {"panel"});
    return view;
}

auto composePty(NodeBuild& node) {
    auto session = node.construct<TerminalWgui::PtySession, TerminalStreamAPI>();
    session.param("shell", &TerminalWgui::PtySession::shell);
    session.param("command", &TerminalWgui::PtySession::command);
    session.param("args", &TerminalWgui::PtySession::args);
    session.param("cwd", &TerminalWgui::PtySession::cwd);
    session.param("title", &TerminalWgui::PtySession::title);
    session.param("cols", &TerminalWgui::PtySession::cols).range(1, 1024);
    session.param("rows", &TerminalWgui::PtySession::rows).range(1, 512);
    session.param("running", &TerminalWgui::PtySession::running);
    session.action("restart", &TerminalWgui::PtySession::restart);
    return session;
}

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<PanelView, composeTerminal>("Terminal"),
    Lattice::implementation<TerminalStreamAPI, composePty>("Pty"),
};

}

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Terminal-wgui",
    .name = "Terminal panels",
    .description = "Wgui interactive PTY terminal panel",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild) {}
