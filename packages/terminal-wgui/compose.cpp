#include <Lattice/Composition.hpp>
#include <Lattice/kernel/ExportsView.hpp>
#include <Lattice/kernel/TreeView.hpp>
#include <array>
#include <terminal-wgui/PtySession.hpp>
#include <wgui/PanelView.hpp>
#include <wgui/TerminalStream.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "Terminal-wgui",
    .name = "Terminal panels",
    .description = "Wgui interactive PTY terminal panel",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {0, 1, 0},
    .dependencies = {{.id = "Wgui"}},
};

namespace {

Lattice::ExportId findExport(const Lattice::ExportsView& exports, Lattice::NodeId node, std::string_view name) {
    for (const auto id : exports.owned(node))
        if (exports.name(id) == name) return id;
    return Lattice::InvalidExportId;
}

Lattice::NodeId findWguiRoot(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, Lattice::NodeId from) {
    for (auto node = from; node != Lattice::InvalidNodeId; node = tree.parent(node)) {
        if (findExport(exports, node, "open_panel") != Lattice::InvalidExportId) return node;
    }
    return Lattice::InvalidNodeId;
}

Lattice::NodeId findPanelNode(const Lattice::TreeView& tree, Lattice::NodeId wguiId, std::string_view panelName) {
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

Lattice::NodeId findChildByName(const Lattice::TreeView& tree, Lattice::NodeId parent, std::string_view name) {
    for (const auto child : tree.children(parent)) {
        const auto info = tree.info(child);
        if (info.state == Lattice::NodeState::Active && info.name == name) return child;
    }
    return Lattice::InvalidNodeId;
}

void setParam(const Lattice::ExportsView& exports, Lattice::NodeId node, std::string_view name,
              const Lattice::Value& value) {
    const auto id = findExport(exports, node, name);
    if (id == Lattice::InvalidExportId) return;
    if (const auto result = exports.set(exports.resolveExport(id), value); !result)
        throw Lattice::Exception<PanelView>("Failed to set '{}': {}", name, result.rejection().message);
}

void openTerminal(const Lattice::TreeView& tree, const Lattice::ExportsView& exports,
                  const Lattice::TreeControl& control, Lattice::NodeId selfId, Lattice::ActionContext& context,
                  const std::string& command, const Lattice::Value& argsValue, const std::string& cwd,
                  const std::string& title, const std::string& group, const std::string& window) {
    const auto wguiId = findWguiRoot(tree, exports, selfId);
    if (wguiId == Lattice::InvalidNodeId)
        throw Lattice::Exception<PanelView>("Terminal-wgui is outside a Wgui workspace");
    const auto openId = findExport(exports, wguiId, "open_panel");
    if (openId == Lattice::InvalidExportId) throw Lattice::Exception<PanelView>("Wgui/open_panel action not found");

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

    const auto panelId = findPanelNode(tree, wguiId, panelName);
    if (panelId == Lattice::InvalidNodeId)
        throw Lattice::Exception<PanelView>("Panel '{}' was not found after creation", panelName);

    const std::string streamName = "terminal-" + panelName;
    auto streamId = findChildByName(tree, panelId, streamName);
    if (streamId == Lattice::InvalidNodeId) streamId = control.add(panelId, "Terminal-wgui::Pty", streamName);

    Lattice::Array normalizedArgs;
    if (argsValue.is<Lattice::Array>())
        normalizedArgs = argsValue.require<Lattice::Array>();
    else if (argsValue.is<std::string>() && !argsValue.require<std::string>().empty())
        normalizedArgs.push_back(argsValue);

    setParam(exports, streamId, "command", Lattice::Value{command});
    setParam(exports, streamId, "args", Lattice::Value{std::move(normalizedArgs)});
    setParam(exports, streamId, "cwd", Lattice::Value{cwd});
    setParam(exports, streamId, "title", Lattice::Value{title});
    context.emit(Lattice::Value{panelName});
}

void restartTerminal(const Lattice::TreeView& tree, const Lattice::ExportsView& exports, Lattice::NodeId selfId,
                     const std::string& panelName) {
    if (panelName.empty()) return;
    const auto wguiId = findWguiRoot(tree, exports, selfId);
    if (wguiId == Lattice::InvalidNodeId) return;
    const auto panelId = findPanelNode(tree, wguiId, panelName);
    if (panelId == Lattice::InvalidNodeId) return;
    const auto streamId = findChildByName(tree, panelId, "terminal-" + panelName);
    if (streamId == Lattice::InvalidNodeId) return;
    const auto restartId = findExport(exports, streamId, "restart");
    if (restartId == Lattice::InvalidExportId) return;
    Lattice::ActionContext call;
    const auto resolved = exports.resolveExport(restartId);
    resolved.invoke(resolved.object, call, {});
}

auto composeTerminal(Lattice::NodeBuild& node) {
    auto view = node.construct<PanelView>(PanelView{WGUI_PANELS, "terminal"});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);

    const auto tree = node.tree();
    const auto exports = node.exports();
    const auto control = node.treeControl();
    const auto selfId = node.id();
    node.action(
        "open",
        [tree, exports, control, selfId](
            Lattice::ActionContext& context, const std::string& command, const Lattice::Value& argsValue,
            const std::string& cwd, const std::string& title, const std::string& group, const std::string& window) {
            openTerminal(tree, exports, control, selfId, context, command, argsValue, cwd, title, group, window);
        },
        {"command", "args", "cwd", "title", "group", "window"});

    node.action("restart",
                [tree, exports, selfId](Lattice::ActionContext&, const std::string& panelName) {
                    restartTerminal(tree, exports, selfId, panelName);
                },
                {"panel"});
    return view;
}

auto composePty(Lattice::NodeBuild& node) {
    auto session = node.construct<TerminalWgui::PtySession, TerminalStreamAPI>();
    session.param("shell", &TerminalWgui::PtySession::shell);
    session.param("command", &TerminalWgui::PtySession::command);
    session.param("args", &TerminalWgui::PtySession::args);
    session.param("cwd", &TerminalWgui::PtySession::cwd);
    session.param("title", &TerminalWgui::PtySession::title);
    session.param("cols", &TerminalWgui::PtySession::cols).range(1, 1024).unit("count");
    session.param("rows", &TerminalWgui::PtySession::rows).range(1, 512).unit("count");
    session.param("running", &TerminalWgui::PtySession::running);
    session.action("restart", &TerminalWgui::PtySession::restart);
    return session;
}

} // namespace

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<PanelView, composeTerminal>("Terminal");
    pkg.impl<TerminalStreamAPI, composePty>("Pty");
}
