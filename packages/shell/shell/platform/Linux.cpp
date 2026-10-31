// Lattice headers go before native X11 headers: X11 defines macros such as None.
#include <lattice-logger/Logger.hpp>

#include "Platform.hpp"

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

#define STB_IMAGE_IMPLEMENTATION
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#endif
#include "stb/stb_image.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace {

constexpr std::string_view kAppId = "LatticeLab";

std::filesystem::path executableDirectory() {
    char buffer[PATH_MAX + 1]{};
    ssize_t len = readlink("/proc/self/exe", buffer, PATH_MAX);
    if (len <= 0) return std::filesystem::current_path();
    buffer[len] = '\0';
    return std::filesystem::path(buffer).parent_path();
}

std::filesystem::path moduleDirectory() {
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&executableDirectory), &info) && info.dli_fname)
        return std::filesystem::path(info.dli_fname).parent_path();
    return {};
}

std::filesystem::path findIconPath() {
    std::vector<std::filesystem::path> roots;
    auto addRoot = [&](std::filesystem::path p) {
        if (p.empty()) return;
        std::error_code ec;
        auto n = std::filesystem::weakly_canonical(p, ec);
        if (!ec) p = std::move(n);
        if (std::find(roots.begin(), roots.end(), p) == roots.end()) roots.push_back(std::move(p));
    };
    addRoot(std::filesystem::current_path());
    addRoot(executableDirectory());
    addRoot(moduleDirectory());

    for (auto root : roots) {
        for (int i = 0; i < 6 && !root.empty(); ++i) {
            const auto path = root / "assets" / "icon.png";
            std::error_code ec;
            if (std::filesystem::is_regular_file(path, ec)) return path;
            if (!root.has_parent_path() || root == root.parent_path()) break;
            root = root.parent_path();
        }
    }
    return {};
}

std::filesystem::path xdgDataHome() {
    if (const char* d = std::getenv("XDG_DATA_HOME"); d && *d) return d;
    if (const char* h = std::getenv("HOME"); h && *h) return std::filesystem::path(h) / ".local" / "share";
    return {};
}

bool installDesktopIcon(const std::filesystem::path& iconPng) {
    const auto data = xdgDataHome();
    if (data.empty()) {
        Logger::warning("Window", "cannot install desktop icon: no HOME/XDG_DATA_HOME");
        return false;
    }

    std::error_code ec;
    const auto iconDir = data / "icons" / "hicolor" / "256x256" / "apps";
    const auto appDir = data / "applications";
    std::filesystem::create_directories(iconDir, ec);
    std::filesystem::create_directories(appDir, ec);

    const auto iconDst = iconDir / std::format("{}.png", kAppId);
    std::filesystem::copy_file(iconPng, iconDst, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        Logger::warning("Window", "failed to copy icon to {}: {}", iconDst.string(), ec.message());
        return false;
    }

    const auto desktop = appDir / std::format("{}.desktop", kAppId);
    const auto exe = executableDirectory() / "LatticeLab";
    std::ofstream out(desktop);
    if (!out) {
        Logger::warning("Window", "failed to write {}", desktop.string());
        return false;
    }
    out << "[Desktop Entry]\n"
        << "Type=Application\n"
        << "Name=LatticeLab\n"
        << "Exec=" << exe.string() << "\n"
        << "Icon=" << iconDst.string() << "\n"
        << "StartupWMClass=" << kAppId << "\n"
        << "Terminal=false\n"
        << "Categories=Science;Education;\n";
    out.close();
    Logger::info("Window", "Wayland app icon via {} (Icon={})", desktop.string(), iconDst.string());
    return true;
}

bool applyX11Icon(GLFWwindow* window, const std::filesystem::path& iconPng) {
    int w = 0, h = 0, c = 0;
    unsigned char* pixels = stbi_load(iconPng.string().c_str(), &w, &h, &c, 4);
    if (!pixels) {
        Logger::warning("Window", "icon decode failed: {} ({})", iconPng.string(),
                        stbi_failure_reason() ? stbi_failure_reason() : "unknown");
        return false;
    }
    GLFWimage icon{w, h, pixels};
    glfwSetWindowIcon(window, 1, &icon);
    stbi_image_free(pixels);
    Logger::info("Window", "X11 icon {}x{} from {}", w, h, iconPng.string());
    return true;
}
}

namespace Shell::Platform {

void prepareWindow() {
    const auto iconPath = findIconPath();
    if (iconPath.empty())
        Logger::warning("Window", "icon not found (assets/icon.png from cwd/exe/plugin)");
    else if (glfwGetPlatform() == GLFW_PLATFORM_WAYLAND)
        installDesktopIcon(iconPath);
}

void decorateWindow(GLFWwindow* window) {
    if (glfwGetPlatform() != GLFW_PLATFORM_X11) return;
    if (const auto iconPath = findIconPath(); !iconPath.empty()) applyX11Icon(window, iconPath);
}

NativeWindow nativeWindow(GLFWwindow* window) {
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
        Logger::error("Window", "unsupported glfw platform {}", platform);
    return native;
}

}
