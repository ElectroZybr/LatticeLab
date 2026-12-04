#include <Lattice/Composition.hpp>
#include <terminal-wgui/PtySession.hpp>
#include <wgui/PanelView.hpp>
#include <wgui/TerminalStream.hpp>

namespace {

auto composeTerminal(NodeBuild& node) {
    auto view = node.construct<PanelView>(PanelView{WGUI_PANELS, "terminal"});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);
    return view;
}

auto composePty(NodeBuild& node) {
    auto session = node.construct<TerminalWgui::PtySession, TerminalStreamAPI>();
    session.param("shell", &TerminalWgui::PtySession::shell);
    session.param("cwd", &TerminalWgui::PtySession::cwd);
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
