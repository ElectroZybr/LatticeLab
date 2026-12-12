#pragma once

// Lattice headers go before native X11 headers: X11 defines macros such as None.
#include <lattice-messages/Messages.hpp>

#include "../NativeWindow.hpp"
#include "../WindowEvent.hpp"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string_view>
#include <vector>

#include <dlfcn.h>
#include <unistd.h>

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_X11
#define GLFW_EXPOSE_NATIVE_WAYLAND
#include <GLFW/glfw3native.h>

#include <stb/stb_image.h>

namespace WindowManager::Platform::Detail {

inline constexpr std::string_view kAppId = "LatticeLab";

inline std::filesystem::path executableDirectory() {
    char buffer[PATH_MAX + 1]{};
    ssize_t len = readlink("/proc/self/exe", buffer, PATH_MAX);
    if (len <= 0) return std::filesystem::current_path();
    buffer[len] = '\0';
    return std::filesystem::path(buffer).parent_path();
}

inline std::filesystem::path moduleDirectory() {
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&executableDirectory), &info) && info.dli_fname)
        return std::filesystem::path(info.dli_fname).parent_path();
    return {};
}

inline std::filesystem::path findIconPath() {
    std::vector<std::filesystem::path> roots;
    for (auto p : {std::filesystem::current_path(), executableDirectory(), moduleDirectory()}) {
        if (p.empty()) continue;
        std::error_code ec;
        if (auto n = std::filesystem::weakly_canonical(p, ec); !ec) p = std::move(n);
        if (std::find(roots.begin(), roots.end(), p) == roots.end()) roots.push_back(std::move(p));
    }
    for (auto root : roots) {
        for (int i = 0; i < 6 && !root.empty(); ++i, root = root.parent_path()) {
            std::error_code ec;
            if (auto p = root / "assets" / "icon.png"; std::filesystem::is_regular_file(p, ec)) return p;
            if (!root.has_parent_path() || root == root.parent_path()) break;
        }
    }
    return {};
}

inline std::filesystem::path xdgDataHome() {
    if (const char* d = std::getenv("XDG_DATA_HOME"); d && *d) return d;
    if (const char* h = std::getenv("HOME"); h && *h) return std::filesystem::path(h) / ".local" / "share";
    return {};
}

inline bool installDesktopIcon(const std::filesystem::path& iconPng) {
    const auto data = xdgDataHome();
    if (data.empty()) return false;
    std::error_code ec;
    const auto iconDir = data / "icons" / "hicolor" / "256x256" / "apps";
    const auto appDir = data / "applications";
    std::filesystem::create_directories(iconDir, ec);
    std::filesystem::create_directories(appDir, ec);
    const auto iconDst = iconDir / std::format("{}.png", kAppId);
    std::filesystem::copy_file(iconPng, iconDst, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) return false;
    const auto desktop = appDir / std::format("{}.desktop", kAppId);
    std::ofstream out(desktop);
    if (!out) return false;
    out << std::format("[Desktop Entry]\nType=Application\nName=LatticeLab\nExec={}\nIcon={}\n"
                       "StartupWMClass={}\nTerminal=false\nCategories=Science;Education;\n",
                       (executableDirectory() / "LatticeLab").string(), iconDst.string(), kAppId);
    return true;
}

inline bool applyX11Icon(GLFWwindow* window, const std::filesystem::path& iconPng) {
    int w = 0, h = 0, c = 0;
    unsigned char* pixels = stbi_load(iconPng.string().c_str(), &w, &h, &c, 4);
    if (!pixels) return false;
    GLFWimage icon{w, h, pixels};
    glfwSetWindowIcon(window, 1, &icon);
    stbi_image_free(pixels);
    return true;
}
template<class Fn>
inline Fn xsym(void* lib, const char* name) {
    return reinterpret_cast<Fn>(dlsym(lib, name));
}

inline void sendX11MoveResize(GLFWwindow* window, long dir) {
    static void* x11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_NOLOAD);
    Display* dpy = (window && glfwGetPlatform() == GLFW_PLATFORM_X11) ? glfwGetX11Display() : nullptr;
    const ::Window win = dpy ? glfwGetX11Window(window) : 0;
    if (!x11 || !dpy || !win) return;
    auto intern = xsym<Atom (*)(Display*, const char*, Bool)>(x11, "XInternAtom");
    auto rootFn = xsym<::Window (*)(Display*)>(x11, "XDefaultRootWindow");
    auto query = xsym<Bool (*)(Display*, ::Window, ::Window*, ::Window*, int*, int*, int*, int*, unsigned int*)>(
        x11, "XQueryPointer");
    auto ungrab = xsym<int (*)(Display*, Time)>(x11, "XUngrabPointer");
    auto send = xsym<Status (*)(Display*, ::Window, Bool, long, XEvent*)>(x11, "XSendEvent");
    auto flush = xsym<int (*)(Display*)>(x11, "XFlush");
    if (!intern || !rootFn || !query || !ungrab || !send || !flush) return;
    const ::Window root = rootFn(dpy);
    ::Window rr{}, rc{};
    int rx = 0, ry = 0, wx = 0, wy = 0;
    unsigned int mask = 0;
    if (!query(dpy, root, &rr, &rc, &rx, &ry, &wx, &wy, &mask)) return;
    ungrab(dpy, CurrentTime);
    XEvent ev{};
    ev.xclient = {ClientMessage, 0, False, dpy, win, intern(dpy, "_NET_WM_MOVERESIZE", False), 32};
    ev.xclient.data.l[0] = rx;
    ev.xclient.data.l[1] = ry;
    ev.xclient.data.l[2] = dir;
    ev.xclient.data.l[3] = 1;
    ev.xclient.data.l[4] = 1;
    send(dpy, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &ev);
    flush(dpy);
}

} // namespace WindowManager::Platform::Detail

namespace WindowManager::Platform {

inline void prepareWindow() {
    const auto iconPath = Detail::findIconPath();
    if (iconPath.empty())
        Lattice::Message::warning("Window", "icon not found (assets/icon.png from cwd/exe/plugin)");
    else if (glfwGetPlatform() == GLFW_PLATFORM_WAYLAND)
        Detail::installDesktopIcon(iconPath);
}

inline void decorateWindow(GLFWwindow* window) {
    if (glfwGetPlatform() != GLFW_PLATFORM_X11) return;
    if (const auto iconPath = Detail::findIconPath(); !iconPath.empty()) Detail::applyX11Icon(window, iconPath);
}

inline void startSystemMove(GLFWwindow* window) { Detail::sendX11MoveResize(window, 8); }

inline void startSystemResize(GLFWwindow* window, WindowEdge edge) {
    static constexpr long kDirs[] = {7, 3, 1, 5, 0, 2, 6, 4}; // Left..BottomRight -> _NET_WM_MOVERESIZE_*
    Detail::sendX11MoveResize(window, kDirs[static_cast<size_t>(edge)]);
}

inline NativeWindow nativeWindow(GLFWwindow* window) {
    NativeWindow native{};
    const int platform = glfwGetPlatform();
    if (platform == GLFW_PLATFORM_WAYLAND) {
        native.kind = NativeWindow::Kind::Wayland;
        native.display = glfwGetWaylandDisplay();
        native.window = glfwGetWaylandWindow(window); // wl_surface*
    } else if (platform == GLFW_PLATFORM_X11) {
        native.kind = NativeWindow::Kind::X11;
        native.display = glfwGetX11Display();
        native.window = reinterpret_cast<void*>(static_cast<uintptr_t>(glfwGetX11Window(window)));
    } else
        Lattice::Message::error("Window", "unsupported glfw platform {}", platform);
    return native;
}

}
