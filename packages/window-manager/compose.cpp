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
#include <window-manager/Sdl3Window.hpp>
#include <window-manager/Window.hpp>
#include <window-manager/WindowAPI.hpp>

extern "C" constinit const Lattice::Package lattice_package{
    .id = "WindowManager",
    .name = "WindowManager",
    .description = "Unified native window host (SDL3/GLFW backends, multi-window loop, shared WindowInput)",
    .author = "ElectroZybr",
    .license = "MIT",
    .homepage = "https://latticelab.dev",
    .version = {1, 0, 0},
    .dependencies = {{.id = "Actions", .min = {1, 0, 0}}},
};

namespace {

auto composeGlfwWindow(Lattice::NodeBuild& slot) { return slot.construct<GlfwWindow, WindowAPI>(); }
auto composeSdl3Window(Lattice::NodeBuild& slot) { return slot.construct<Sdl3Window, WindowAPI>(); }

template<class T, class S>
void natParam(Lattice::ObjectBuild<ManagedWindow>& w, std::string_view n, T (WindowAPI::*g)() const,
              void (WindowAPI::*s)(S), std::optional<T> ManagedWindow::* pending) {
    w.param(n, [g, pending](const ManagedWindow& m) {
         return m.native ? (m.native->*g)() : (m.*pending).value_or(T{});
     }).setter([s, pending](ManagedWindow& m, const T& v) {
        if (m.native)
            (m.native->*s)(v);
        else
            m.*pending = v;
        return Lattice::ParamResult{};
    });
}

auto composeManagedWindow(Lattice::NodeBuild& node) {
    auto native = node.addSlot<WindowAPI>("native");
    native.select("WindowManager::Sdl3");
    node.addSlot<FrameAPI>("frame");
    auto win = node.construct<ManagedWindow>();
    natParam(win, "position", &WindowAPI::windowPosition, &WindowAPI::setWindowPosition,
             &ManagedWindow::pendingPosition);
    natParam(win, "size", &WindowAPI::windowSize, &WindowAPI::setWindowSize, &ManagedWindow::pendingSize);
    natParam(win, "maximized", &WindowAPI::maximized, &WindowAPI::setMaximized, &ManagedWindow::pendingMaximized);
    natParam(win, "fullscreen", &WindowAPI::fullscreen, &WindowAPI::setFullscreen, &ManagedWindow::pendingFullscreen);
    win.param("decorated", &ManagedWindow::decorated).setter([](ManagedWindow& self, const bool& v) {
        self.decorated = v;
        if (self.native) self.native->setDecorated(v);
        return Lattice::ParamResult{};
    });
    win.action("minimize", &ManagedWindow::minimize);
    win.action("maximize", &ManagedWindow::maximize);
    win.action("close", &ManagedWindow::close);
    return win;
}

void configureManagedWindow(Lattice::NodeConfigure node) {
    auto* win = node.self<ManagedWindow>();
    if (!win) return;
    win->name = std::string(node.name());
    win->native = node.find<WindowAPI>("native");
    win->frame = node.find<FrameAPI>("frame");
    if (!win->native) return;
    win->native->setDecorated(win->decorated);
    if (win->native != win->shownNative) {
        win->shownNative = win->native;
        win->apply(win->pendingPosition, &WindowAPI::setWindowPosition);
        win->apply(win->pendingSize, &WindowAPI::setWindowSize);
        win->apply(win->pendingMaximized, &WindowAPI::setMaximized);
        win->apply(win->pendingFullscreen, &WindowAPI::setFullscreen);
        win->native->show();
    }
}

std::string createManagedWindow(const Lattice::Collection<ManagedWindow>& windows, Lattice::ExportsView exports,
                                std::optional<std::string> name, std::optional<std::string> frame) {
    std::string winName = name.value_or(std::string{});
    if (!winName.empty() && windows.contains(winName))
        throw Lattice::Exception<WindowSystem>("Window '{}' already exists", winName);
    for (int i = 1; winName.empty() || windows.contains(winName); ++i) winName = std::format("popout-{}", i);
    std::string frameName = frame.value_or(std::string{});
    if (frameName.empty())
        if (auto mainWin = windows.find("main"))
            if (auto v = exports.value(exports.find(mainWin.id(), "frame")); v && v->is<std::string>())
                frameName = v->get<std::string>();
    const Lattice::NodeId winId = windows.add(winName, "WindowManager::Window");
    if (frameName.empty()) return winName;
    try {
        const auto frameId = exports.find(winId, "frame");
        if (frameId == Lattice::InvalidExportId)
            throw Lattice::Exception<WindowSystem>("Window '{}' has no frame choice", winName);
        const auto result = exports.set(exports.resolveExport(frameId), Lattice::Value{frameName});
        if (!result) throw Lattice::Exception<WindowSystem>("{}", result.rejection().message);
    } catch (...) {
        windows.remove(winId);
        throw;
    }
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

extern "C" void provide(Lattice::PackageBuild& pkg) {
    pkg.impl<WindowAPI, composeGlfwWindow>("Glfw");
    pkg.impl<WindowAPI, composeSdl3Window>("Sdl3");
    pkg.impl<composeManagedWindow>("Window", configureManagedWindow);
}

extern "C" void compose(Lattice::NodeBuild root) {
    root.focus<InputTargetAPI>();
    auto router = root.mount<ActionRouter>();
    auto loop = root.construct<WindowSystem>(router);
    loop.service(&WindowSystem::run, &WindowSystem::requestStop, Lattice::ServiceLaunch::Host);
    auto loopRef = loop.ref();
    auto windows = root.collection<ManagedWindow>();
    auto exports = root.exports();
    loop.onMaintain([windows](WindowSystem& self) { pruneClosedWindows(windows, self); });
    root.action("new_window",
                [windows, exports](std::optional<std::string> n, std::optional<std::string> f) {
                    return createManagedWindow(windows, exports, std::move(n), std::move(f));
                },
                {"name", "frame"});
    auto winAct = [&](std::string_view act, auto fn) {
        root.action(act,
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

extern "C" void configure(Lattice::NodeConfigure root) {
    auto* loop = root.self<WindowSystem>();
    if (!loop) return;
    loop->setWindows(root.children<ManagedWindow>());
    Lattice::NodeId target = Lattice::InvalidNodeId;
    try {
        target = root.focusId<InputTargetAPI>();
    } catch (const std::exception&) {}
    loop->setTarget(target == Lattice::InvalidNodeId ? root.id() : target);
}
