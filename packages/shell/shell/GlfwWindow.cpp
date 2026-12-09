#include "GlfwWindow.hpp"
#include <lattice-tools/Exception.hpp>
#include <lattice-messages/Messages.hpp>

#include <format>
#include <string>
#include <utility>

#include "GlfwKeyboard.hpp"
#include "GlfwMouse.hpp"

// Native headers may define macros; parse the ordinary headers first.
#include "platform/Platform.hpp"

namespace {

bool monitorWorkArea(GLFWmonitor* monitor, int& x, int& y, int& w, int& h) {
    if (!monitor) return false;
    glfwGetMonitorWorkarea(monitor, &x, &y, &w, &h);
    return w > 0 && h > 0;
}

} // namespace

// ============================================================
// ctor / dtor / move
// ============================================================

GlfwWindow::GlfwWindow(GlfwKeyboard& keyboard, GlfwMouse& mouse) : keyboard_(&keyboard), mouse_(&mouse) {
    createWindow();
}

void GlfwWindow::createWindow() {
    if (window_) return;

    if (!glfwInit()) { throw Lattice::Exception<GlfwWindow>("Failed to initialize GLFW"); }

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_DECORATED, GLFW_TRUE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_AUTO_ICONIFY, GLFW_FALSE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

#if defined(GLFW_X11_CLASS_NAME)
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "LatticeLab");
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "LatticeLab");
#endif
#if defined(GLFW_WAYLAND_APP_ID)
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, "LatticeLab");
#endif
    Shell::Platform::prepareWindow();

    int monitorCount = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&monitorCount);
    GLFWmonitor* monitor = glfwGetPrimaryMonitor();
    if (monitors && state_.monitorIndex >= 0 && state_.monitorIndex < monitorCount) {
        monitor = monitors[state_.monitorIndex];
    }
    // No display (ssh, a server): an error to report, not a null monitor to crash on.
    if (!monitor) {
        glfwTerminate();
        throw Lattice::Exception<GlfwWindow>("No display: a window needs a monitor");
    }

    const GLFWvidmode* mode = glfwGetVideoMode(monitor);
    const int w = state_.fullscreen && mode ? mode->width : state_.width;
    const int h = state_.fullscreen && mode ? mode->height : state_.height;

    const std::string title = std::format("{} {}", state_.name, BUILD_VERSION);

    window_ = glfwCreateWindow(w, h, title.c_str(), state_.fullscreen ? monitor : nullptr, nullptr);

    if (!window_) {
        glfwTerminate();
        throw Lattice::Exception<GlfwWindow>("Failed to create GLFW window");
    }

    windowOwner_ = std::shared_ptr<GLFWwindow>(window_, glfwDestroyWindow);

    if (!state_.fullscreen) {
        glfwSetWindowPos(window_, state_.x, state_.y);
        if (state_.maximized) { glfwMaximizeWindow(window_); }
    }

    const int platform = glfwGetPlatform();
    const char* platformName = platform == GLFW_PLATFORM_WAYLAND ? "Wayland"
                               : platform == GLFW_PLATFORM_X11   ? "X11"
                               : platform == GLFW_PLATFORM_WIN32 ? "Win32"
                               : platform == GLFW_PLATFORM_COCOA ? "Cocoa"
                                                                 : "unknown";
    Lattice::Message::info("Window", "created {}x{} at {},{} ({})", w, h, state_.x, state_.y, platformName);
    Shell::Platform::decorateWindow(window_);

    setupCallbacks();

    double x = 0.0, y = 0.0;
    glfwGetCursorPos(window_, &x, &y);
    mouse_->onMove(x, y);

    if (!state_.fullscreen) { syncFromWindow(); }

    show();
}

void GlfwWindow::setupCallbacks() {
    glfwSetWindowUserPointer(window_, this);

    glfwSetWindowPosCallback(window_, [](GLFWwindow* w, int x, int y) {
        if (auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w))) {
            if (self->state_.fullscreen || self->state_.maximized) return;
            self->state_.x = x;
            self->state_.y = y;
            self->state_.monitorIndex = self->monitorIndex(self->currentMonitor());
            Lattice::Message::info("Window", "moved {},{}", x, y);
        }
    });

    glfwSetWindowSizeCallback(window_, [](GLFWwindow* w, int width, int height) {
        if (auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w))) {
            if (self->state_.fullscreen || self->state_.maximized || width <= 0 || height <= 0) return;
            self->state_.width = width;
            self->state_.height = height;
            self->state_.monitorIndex = self->monitorIndex(self->currentMonitor());
            Lattice::Message::info("Window", "resized {}x{}", width, height);
        }
    });

    glfwSetWindowMaximizeCallback(window_, [](GLFWwindow* w, int maximized) {
        if (auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w))) {
            if (self->state_.fullscreen) return;

            self->state_.maximized = maximized == GLFW_TRUE;
            Lattice::Message::info("Window", "{}", self->state_.maximized ? "maximized" : "restored");

            if (!self->state_.maximized)
                self->syncFromWindow();
            else
                self->state_.monitorIndex = self->monitorIndex(self->currentMonitor());
        }
    });

    glfwSetKeyCallback(window_, [](GLFWwindow* w, int key, int, int action, int) {
        if (auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w))) self->keyboard_->onKey(key, action);
    });

    glfwSetMouseButtonCallback(window_, [](GLFWwindow* w, int button, int action, int) {
        if (auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w))) self->mouse_->onButton(button, action);
    });

    glfwSetCursorPosCallback(window_, [](GLFWwindow* w, double x, double y) {
        if (auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w))) self->mouse_->onMove(x, y);
    });

    glfwSetScrollCallback(window_, [](GLFWwindow* w, double x, double y) {
        if (auto* self = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w))) self->mouse_->onScroll(x, y);
    });
}

GlfwWindow::~GlfwWindow() {
    if (window_) {
        glfwSetWindowUserPointer(window_, nullptr);
        window_ = nullptr;
    }
}

// ============================================================
// WindowAPI
// ============================================================

bool GlfwWindow::shouldClose() const { return window_ && glfwWindowShouldClose(window_); }

void GlfwWindow::requestClose() {
    if (window_) { glfwSetWindowShouldClose(window_, GLFW_TRUE); }
}

void GlfwWindow::pollEvents() {
    keyboard_->beginFrame();
    mouse_->beginFrame();
    glfwPollEvents();
}

glm::vec2 GlfwWindow::windowSize() const {
    if (!window_) return {0.f, 0.f};
    int w = 0, h = 0;
    glfwGetWindowSize(window_, &w, &h);
    return {static_cast<float>(w), static_cast<float>(h)};
}

glm::vec2 GlfwWindow::framebufferSize() const {
    if (!window_) return {0.f, 0.f};
    int w = 0, h = 0;
    glfwGetFramebufferSize(window_, &w, &h);
    return {static_cast<float>(w), static_cast<float>(h)};
}

float GlfwWindow::contentScale() const {
    if (!window_) return 1.f;
    float x = 1.f, y = 1.f;
    glfwGetWindowContentScale(window_, &x, &y);
    return x;
}

bool GlfwWindow::fullscreen() const { return state_.fullscreen; }

void GlfwWindow::setFullscreen(bool enabled) {
    if (!window_ || enabled == state_.fullscreen) return;

    if (enabled) {
        syncFromWindow();
        auto* monitor = currentMonitor();
        if (!monitor) monitor = monitorByIndex(state_.monitorIndex);
        if (!monitor) return;

        state_.monitorIndex = monitorIndex(monitor);
        applyFullscreen(monitor);
        state_.fullscreen = true;
        Lattice::Message::info("Window", "fullscreen on (monitor {})", state_.monitorIndex);
    } else {
        applyWindowed();
        state_.fullscreen = false;
        syncFromWindow();
        Lattice::Message::info("Window", "fullscreen off {}x{} at {},{}", state_.width, state_.height, state_.x,
                               state_.y);
    }
}

void GlfwWindow::show() {
    if (window_) { glfwShowWindow(window_); }
}

void GlfwWindow::setTitle(std::string_view title) {
    if (window_) { glfwSetWindowTitle(window_, std::string(title).c_str()); }
}

NativeWindow GlfwWindow::native() const {
    NativeWindow n = window_ ? Shell::Platform::nativeWindow(window_) : NativeWindow{};
    n.owner = windowOwner_;
    return n;
}

GLFWmonitor* GlfwWindow::monitorByIndex(int index) const {
    int count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    if (!monitors || index < 0 || index >= count) return nullptr;
    return monitors[index];
}

int GlfwWindow::monitorIndex(GLFWmonitor* monitor) const {
    int count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    if (!monitors || !monitor) return 0;
    for (int i = 0; i < count; ++i)
        if (monitors[i] == monitor) return i;
    return 0;
}

GLFWmonitor* GlfwWindow::currentMonitor() const {
    if (!window_) return glfwGetPrimaryMonitor();

    if (auto* fs = glfwGetWindowMonitor(window_)) return fs;

    int wx = 0, wy = 0, ww = 0, wh = 0;
    glfwGetWindowPos(window_, &wx, &wy);
    glfwGetWindowSize(window_, &ww, &wh);
    const int cx = wx + ww / 2;
    const int cy = wy + wh / 2;

    int count = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&count);
    if (!monitors || count <= 0) return glfwGetPrimaryMonitor();

    GLFWmonitor* best = monitors[0];
    int bestOverlap = -1;

    for (int i = 0; i < count; ++i) {
        int mx = 0, my = 0;
        glfwGetMonitorPos(monitors[i], &mx, &my);
        const GLFWvidmode* mode = glfwGetVideoMode(monitors[i]);
        if (!mode) continue;

        if (cx >= mx && cx < mx + mode->width && cy >= my && cy < my + mode->height) return monitors[i];

        const int ow = std::max(0, std::min(wx + ww, mx + mode->width) - std::max(wx, mx));
        const int oh = std::max(0, std::min(wy + wh, my + mode->height) - std::max(wy, my));
        const int overlap = ow * oh;
        if (overlap > bestOverlap) {
            bestOverlap = overlap;
            best = monitors[i];
        }
    }
    return best;
}

void GlfwWindow::syncFromWindow() {
    if (!window_ || state_.fullscreen) return;

    state_.maximized = glfwGetWindowAttrib(window_, GLFW_MAXIMIZED) == GLFW_TRUE;
    auto* monitor = currentMonitor();
    state_.monitorIndex = monitorIndex(monitor);

    if (!state_.maximized) {
        glfwGetWindowPos(window_, &state_.x, &state_.y);
        glfwGetWindowSize(window_, &state_.width, &state_.height);
        return;
    }

    if (monitor && monitorWorkArea(monitor, state_.x, state_.y, state_.width, state_.height)) return;

    glfwGetWindowPos(window_, &state_.x, &state_.y);
    glfwGetWindowSize(window_, &state_.width, &state_.height);
}

void GlfwWindow::applyWindowed() {
    if (!window_) return;

    int x = state_.x, y = state_.y, w = state_.width, h = state_.height;
    if (state_.maximized) {
        if (auto* mon = monitorByIndex(state_.monitorIndex)) monitorWorkArea(mon, x, y, w, h);
    }

    glfwSetWindowMonitor(window_, nullptr, x, y, w, h, GLFW_DONT_CARE);
    if (state_.maximized) glfwMaximizeWindow(window_);
    glfwFocusWindow(window_);
}

void GlfwWindow::applyFullscreen(GLFWmonitor* monitor) {
    if (!window_ || !monitor) return;
    const GLFWvidmode* mode = glfwGetVideoMode(monitor);
    if (!mode) return;

    glfwSetWindowMonitor(window_, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
    glfwFocusWindow(window_);
}
