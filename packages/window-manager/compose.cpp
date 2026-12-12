#include <format>
#include <optional>
#include <string>
#include <vector>

#include <Lattice/Composition.hpp>
#include <actions/ActionRouter.hpp>
#include <actions/InputTargetAPI.hpp>
#include <lattice-tools/Exception.hpp>
#include <window-manager/FrameAPI.hpp>
#include <window-manager/GlfwWindow.hpp>
#include <window-manager/Window.hpp>
#include <window-manager/WindowAPI.hpp>

namespace {

auto composeGlfwWindow(NodeBuild& slot) { return slot.construct<GlfwWindow, WindowAPI>(); }

template<class T, class S>
void natParam(Lattice::ObjectBuild<ManagedWindow>& w, std::string_view n, T (WindowAPI::*g)() const,
              void (WindowAPI::*s)(S)) {
    w.param(
        n, [g](const ManagedWindow& m) { return m.native ? (m.native->*g)() : T{}; },
        [s](ManagedWindow& m, const T& v) {
            if (m.native) (m.native->*s)(v);
            return Lattice::ParamResult{};
        });
}

auto composeManagedWindow(NodeBuild& node) {
    node.addSlot<WindowAPI>("native");
    node.addSlot<FrameAPI>("frame");
    auto win = node.construct<ManagedWindow>();
    natParam(win, "position", &WindowAPI::windowPosition, &WindowAPI::setWindowPosition);
    natParam(win, "size", &WindowAPI::windowSize, &WindowAPI::setWindowSize);
    natParam(win, "maximized", &WindowAPI::maximized, &WindowAPI::setMaximized);
    natParam(win, "fullscreen", &WindowAPI::fullscreen, &WindowAPI::setFullscreen);
    win.param(
        "decorated", [](const ManagedWindow& self) { return self.decorated; },
        [](ManagedWindow& self, const bool& v) {
            self.decorated = v;
            if (self.native) self.native->setDecorated(v);
            return Lattice::ParamResult{};
        });
    win.action("minimize", &ManagedWindow::minimize);
    win.action("maximize", &ManagedWindow::maximize);
    win.action("close", &ManagedWindow::close);
    return win;
}

void configureManagedWindow(NodeConfigure node) {
    auto* win = node.self<ManagedWindow>();
    if (!win) return;
    win->name = std::string(node.name());
    win->native = node.find<WindowAPI>("native");
    win->frame = node.find<FrameAPI>("frame");
    if (!win->native) return;
    win->native->setDecorated(win->decorated);
    if (win->native != win->shownNative) {
        win->shownNative = win->native;
        win->native->show();
    }
}

std::string createManagedWindow(const Lattice::Collection<ManagedWindow>& windows, ExportsView exports,
                                std::optional<std::string> name, std::optional<std::string> frame) {
    std::string winName = name.value_or(std::string{});
    if (!winName.empty() && windows.contains(winName))
        throw Lattice::Exception<WindowSystem>("Window '{}' already exists", winName);
    for (int i = 1; winName.empty() || windows.contains(winName); ++i) winName = std::format("popout-{}", i);
    const Lattice::NodeId winId = windows.add(winName, "WindowManager::Window");
    std::string frameName = frame.value_or(std::string{});
    if (frameName.empty())
        if (auto mainWin = windows.find("main"))
            if (auto v = exports.value(exports.find(mainWin.id(), "frame")); v && v->is<std::string>())
                frameName = v->get<std::string>();
    if (!frameName.empty())
        if (const auto fId = exports.find(winId, "frame"); fId != Lattice::InvalidExportId)
            if (const auto res = exports.set(exports.resolveExport(fId), Lattice::Value{frameName}); !res.ok())
                throw Lattice::Exception<WindowSystem>("{}", res.rejection().message);
    return winName;
}

void pruneClosedWindows(const Lattice::Collection<ManagedWindow>& windows, const WindowSystem& self) {
    std::vector<std::string> closed;
    size_t openCount = 0;
    for (const auto* w : self.windows())
        if (w && w->native) (w->native->shouldClose() ? closed.push_back(w->name) : void(++openCount));
    if (openCount > 0)
        for (const auto& n : closed) windows.remove(n);
}

} // namespace

constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<WindowAPI, composeGlfwWindow>("Glfw"),
    Lattice::implementation<ManagedWindow, composeManagedWindow>("Window", configureManagedWindow),
};

extern "C" constinit const Lattice::Package lattice_package{
    .id = "WindowManager",
    .name = "WindowManager",
    .description = "Unified native window host (GLFW backend, multi-window loop, shared WindowInput)",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Actions", .min = {1, 0, 0}}},
    .implementations = implementations,
};

extern "C" void compose(NodeBuild root) {
    root.focus<InputTargetAPI>();
    auto router = root.mount<ActionRouter>();
    auto loop = root.construct<WindowSystem>(router);
    loop.service(&WindowSystem::run, &WindowSystem::requestStop, ServiceLaunch::Host);
    auto loopRef = loop.ref();
    auto windows = root.collection<ManagedWindow>();
    auto exports = root.exports();
    loop.onMaintain([windows](WindowSystem& self) { pruneClosedWindows(windows, self); });
    root.action<std::optional<std::string>, std::optional<std::string>>(
        "new_window",
        [windows, exports](Lattice::ActionContext& ctx, std::optional<std::string> n, std::optional<std::string> f) {
            ctx.emit(Lattice::Value{createManagedWindow(windows, exports, std::move(n), std::move(f))});
        },
        {"name", "frame"});
    auto winAct = [&](std::string_view act, auto fn) {
        root.action<std::optional<std::string>>(act,
                                                [loopRef, fn](std::optional<std::string> w) {
                                                    if (auto* m = loopRef->findWindow(w.value_or(""))) (m->*fn)();
                                                },
                                                {"window"});
    };
    winAct("close_window", &ManagedWindow::close);
    winAct("minimize_window", &ManagedWindow::minimize);
    winAct("maximize_window", &ManagedWindow::maximize);
    root.action("quit", [loopRef] { loopRef->requestStop(); });
    root.compose("WindowManager::Window", "main");
}

extern "C" void configure(NodeConfigure root) {
    auto* loop = root.self<WindowSystem>();
    if (!loop) return;
    loop->setWindows(root.children<ManagedWindow>());
    Lattice::NodeId target = Lattice::InvalidNodeId;
    try {
        target = root.focusId<InputTargetAPI>();
    } catch (const std::exception&) {}
    loop->setTarget(target == Lattice::InvalidNodeId ? root.id() : target);
}
