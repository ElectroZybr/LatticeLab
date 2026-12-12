#include "GlfwWindow.hpp"
#include <lattice-tools/Exception.hpp>
#include <lattice-messages/Messages.hpp>

#include <format>
#include <mutex>
#include <string>
#include <utility>

// Native headers may define macros; parse the ordinary headers first.
#include "platform/FileDialog.hpp"
#include "platform/Platform.hpp"

namespace {

std::mutex glfwMutex;
int glfwRefs = 0;

bool acquireGlfw() {
    std::scoped_lock lock(glfwMutex);
    if (glfwRefs == 0 && !glfwInit()) return false;
    ++glfwRefs;
    return true;
}

void releaseGlfw() {
    std::scoped_lock lock(glfwMutex);
    if (glfwRefs > 0 && --glfwRefs == 0) glfwTerminate();
}

uint8_t toWindowMods(int glfwMods) noexcept {
    uint8_t out = 0;
    if (glfwMods & GLFW_MOD_SHIFT) out |= WindowMod::Shift;
    if (glfwMods & GLFW_MOD_CONTROL) out |= WindowMod::Ctrl;
    if (glfwMods & GLFW_MOD_ALT) out |= WindowMod::Alt;
    if (glfwMods & GLFW_MOD_SUPER) out |= WindowMod::Super;
    if (glfwMods & GLFW_MOD_CAPS_LOCK) out |= WindowMod::CapsLock;
    if (glfwMods & GLFW_MOD_NUM_LOCK) out |= WindowMod::NumLock;
    return out;
}

int toMouseButton(int b) noexcept {
    static constexpr int btns[] = {GLFW_MOUSE_BUTTON_LEFT, GLFW_MOUSE_BUTTON_RIGHT, GLFW_MOUSE_BUTTON_MIDDLE,
                                   GLFW_MOUSE_BUTTON_4, GLFW_MOUSE_BUTTON_5};
    for (int i = 0; i < 5; ++i)
        if (btns[i] == b) return i;
    return -1;
}

int toGlfwCursor(WindowCursor shape) noexcept {
    static constexpr int map[] = {GLFW_ARROW_CURSOR,         GLFW_IBEAM_CURSOR,       GLFW_CROSSHAIR_CURSOR,
                                  GLFW_POINTING_HAND_CURSOR, GLFW_RESIZE_EW_CURSOR,   GLFW_RESIZE_NS_CURSOR,
                                  GLFW_RESIZE_NWSE_CURSOR,   GLFW_RESIZE_NESW_CURSOR, GLFW_RESIZE_ALL_CURSOR,
                                  GLFW_NOT_ALLOWED_CURSOR};
    const auto i = static_cast<size_t>(shape);
    return i < std::size(map) ? map[i] : GLFW_ARROW_CURSOR;
}

bool monitorWorkArea(GLFWmonitor* monitor, int& x, int& y, int& w, int& h) {
    if (!monitor) return false;
    glfwGetMonitorWorkarea(monitor, &x, &y, &w, &h);
    return w > 0 && h > 0;
}

} // namespace

GlfwWindow::GlfwWindow() { createWindow(); }

void GlfwWindow::createWindow() {
    if (window_) return;
    if (!acquireGlfw()) throw Lattice::Exception<GlfwWindow>("Failed to initialize GLFW");
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_DECORATED, state_.decorated ? GLFW_TRUE : GLFW_FALSE);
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
    WindowManager::Platform::prepareWindow();
    int monitorCount = 0;
    GLFWmonitor** monitors = glfwGetMonitors(&monitorCount);
    GLFWmonitor* monitor = (monitors && state_.monitorIndex >= 0 && state_.monitorIndex < monitorCount)
                               ? monitors[state_.monitorIndex]
                               : glfwGetPrimaryMonitor();
    if (!monitor) {
        releaseGlfw();
        throw Lattice::Exception<GlfwWindow>("No display: a window needs a monitor");
    }
    const GLFWvidmode* mode = glfwGetVideoMode(monitor);
    const int w = state_.fullscreen && mode ? mode->width : state_.width;
    const int h = state_.fullscreen && mode ? mode->height : state_.height;
    const std::string title = std::format("{} {}", state_.name, BUILD_VERSION);
    window_ = glfwCreateWindow(w, h, title.c_str(), state_.fullscreen ? monitor : nullptr, nullptr);
    if (!window_) {
        releaseGlfw();
        throw Lattice::Exception<GlfwWindow>("Failed to create GLFW window");
    }
    windowOwner_ = std::shared_ptr<GLFWwindow>(window_, [](GLFWwindow* win) {
        glfwDestroyWindow(win);
        releaseGlfw();
    });
    if (!state_.fullscreen) {
        if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND) glfwSetWindowPos(window_, state_.x, state_.y);
        if (state_.maximized) glfwMaximizeWindow(window_);
    }
    Lattice::Message::info("Window", "created {}x{} at {},{}", w, h, state_.x, state_.y);
    WindowManager::Platform::decorateWindow(window_);
    setupCallbacks();
    if (!state_.fullscreen) syncFromWindow();
}

void GlfwWindow::setupCallbacks() {
    glfwSetWindowUserPointer(window_, this);

    glfwSetWindowPosCallback(window_, [](GLFWwindow* w, int x, int y) {
        if (auto* s = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w));
            s && !s->state_.fullscreen && !s->state_.maximized) {
            s->state_.x = x;
            s->state_.y = y;
            s->state_.monitorIndex = s->monitorIndex(s->currentMonitor());
        }
    });
    glfwSetWindowSizeCallback(window_, [](GLFWwindow* w, int width, int height) {
        if (auto* s = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w));
            s && !s->state_.fullscreen && !s->state_.maximized && width > 0 && height > 0) {
            s->state_.width = width;
            s->state_.height = height;
            s->state_.monitorIndex = s->monitorIndex(s->currentMonitor());
        }
    });
    glfwSetWindowMaximizeCallback(window_, [](GLFWwindow* w, int maximized) {
        if (auto* s = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w)); s && !s->state_.fullscreen) {
            s->state_.maximized = maximized == GLFW_TRUE;
            if (!s->state_.maximized)
                s->syncFromWindow();
            else
                s->state_.monitorIndex = s->monitorIndex(s->currentMonitor());
        }
    });

    glfwSetKeyCallback(window_, [](GLFWwindow* w, int key, int, int action, int mods) {
        if (auto* s = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w))) {
            s->lastMods_ = toWindowMods(mods);
            if (const auto c = GlfwWindow::keyName(key); !c.empty())
                s->events_.push_back({WindowEvent::Kind::Key, 0, 0, 0, action != GLFW_RELEASE, action == GLFW_REPEAT, c,
                                      0, s->lastMods_});
        }
    });
    glfwSetCharCallback(window_, [](GLFWwindow* w, unsigned int cp) {
        if (auto* s = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w)))
            s->events_.push_back({WindowEvent::Kind::Char, 0, 0, 0, false, false, {}, cp, s->lastMods_});
    });
    glfwSetMouseButtonCallback(window_, [](GLFWwindow* w, int btn, int action, int mods) {
        if (auto* s = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w))) {
            s->lastMods_ = toWindowMods(mods);
            if (const int m = toMouseButton(btn); m >= 0)
                s->events_.push_back(
                    {WindowEvent::Kind::MouseButton, 0, 0, m, action != GLFW_RELEASE, false, {}, 0, s->lastMods_});
        }
    });
    glfwSetCursorPosCallback(window_, [](GLFWwindow* w, double x, double y) {
        if (auto* s = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w)))
            s->events_.push_back(
                {WindowEvent::Kind::MouseMove, float(x), float(y), 0, false, false, {}, 0, s->lastMods_});
    });
    glfwSetCursorEnterCallback(window_, [](GLFWwindow* w, int entered) {
        if (auto* s = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w)); s && !entered)
            s->events_.push_back({WindowEvent::Kind::MouseLeave});
    });
    glfwSetScrollCallback(window_, [](GLFWwindow* w, double x, double y) {
        if (auto* s = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w)))
            s->events_.push_back(
                {WindowEvent::Kind::MouseWheel, float(x), float(y), 0, false, false, {}, 0, s->lastMods_});
    });
    glfwSetWindowFocusCallback(window_, [](GLFWwindow* w, int focused) {
        if (auto* s = static_cast<GlfwWindow*>(glfwGetWindowUserPointer(w))) {
            s->focused_ = focused == GLFW_TRUE;
            if (!s->focused_ && s->pointerLocked_) s->setPointerLock(false);
            s->events_.push_back({WindowEvent::Kind::Focus, 0, 0, 0, s->focused_});
        }
    });
}

GlfwWindow::~GlfwWindow() {
    if (window_) {
        glfwSetWindowUserPointer(window_, nullptr);
        glfwSetCursor(window_, nullptr);
        window_ = nullptr;
    }
    for (auto*& cursor : cursors_) {
        if (cursor) {
            glfwDestroyCursor(cursor);
            cursor = nullptr;
        }
    }
}

// ============================================================
// WindowAPI
// ============================================================

bool GlfwWindow::shouldClose() const { return window_ && glfwWindowShouldClose(window_); }

void GlfwWindow::requestClose() {
    if (window_) { glfwSetWindowShouldClose(window_, GLFW_TRUE); }
}

void GlfwWindow::pollEvents() { glfwPollEvents(); }

void GlfwWindow::minimize() {
    if (window_) glfwIconifyWindow(window_);
}

void GlfwWindow::setDecorated(bool enabled) {
    if (state_.decorated == enabled) return;
    state_.decorated = enabled;
    if (window_) glfwSetWindowAttrib(window_, GLFW_DECORATED, enabled ? GLFW_TRUE : GLFW_FALSE);
}

void GlfwWindow::startSystemMove() {
    if (window_) WindowManager::Platform::startSystemMove(window_);
}

void GlfwWindow::startSystemResize(WindowEdge edge) {
    if (window_) WindowManager::Platform::startSystemResize(window_, edge);
}

std::string_view GlfwWindow::keyName(int key) noexcept {
    if (key >= GLFW_KEY_A && key <= GLFW_KEY_Z) {
        static constexpr std::array<std::string_view, 26> k{
            "KeyA", "KeyB", "KeyC", "KeyD", "KeyE", "KeyF", "KeyG", "KeyH", "KeyI", "KeyJ", "KeyK", "KeyL", "KeyM",
            "KeyN", "KeyO", "KeyP", "KeyQ", "KeyR", "KeyS", "KeyT", "KeyU", "KeyV", "KeyW", "KeyX", "KeyY", "KeyZ"};
        return k[size_t(key - GLFW_KEY_A)];
    }
    if (key >= GLFW_KEY_0 && key <= GLFW_KEY_9) {
        static constexpr std::array<std::string_view, 10> k{"Digit0", "Digit1", "Digit2", "Digit3", "Digit4",
                                                            "Digit5", "Digit6", "Digit7", "Digit8", "Digit9"};
        return k[size_t(key - GLFW_KEY_0)];
    }
    if (key >= GLFW_KEY_F1 && key <= GLFW_KEY_F12) {
        static constexpr std::array<std::string_view, 12> k{"F1", "F2", "F3", "F4",  "F5",  "F6",
                                                            "F7", "F8", "F9", "F10", "F11", "F12"};
        return k[size_t(key - GLFW_KEY_F1)];
    }
    if (key >= GLFW_KEY_KP_0 && key <= GLFW_KEY_KP_9) {
        static constexpr std::array<std::string_view, 10> k{"Numpad0", "Numpad1", "Numpad2", "Numpad3", "Numpad4",
                                                            "Numpad5", "Numpad6", "Numpad7", "Numpad8", "Numpad9"};
        return k[size_t(key - GLFW_KEY_KP_0)];
    }
    static constexpr std::pair<int, std::string_view> kSpecial[] = {{GLFW_KEY_SPACE, "Space"},
                                                                    {GLFW_KEY_APOSTROPHE, "Quote"},
                                                                    {GLFW_KEY_COMMA, "Comma"},
                                                                    {GLFW_KEY_MINUS, "Minus"},
                                                                    {GLFW_KEY_PERIOD, "Period"},
                                                                    {GLFW_KEY_SLASH, "Slash"},
                                                                    {GLFW_KEY_SEMICOLON, "Semicolon"},
                                                                    {GLFW_KEY_EQUAL, "Equal"},
                                                                    {GLFW_KEY_LEFT_BRACKET, "BracketLeft"},
                                                                    {GLFW_KEY_BACKSLASH, "Backslash"},
                                                                    {GLFW_KEY_RIGHT_BRACKET, "BracketRight"},
                                                                    {GLFW_KEY_GRAVE_ACCENT, "Backquote"},
                                                                    {GLFW_KEY_ESCAPE, "Escape"},
                                                                    {GLFW_KEY_ENTER, "Enter"},
                                                                    {GLFW_KEY_TAB, "Tab"},
                                                                    {GLFW_KEY_BACKSPACE, "Backspace"},
                                                                    {GLFW_KEY_INSERT, "Insert"},
                                                                    {GLFW_KEY_DELETE, "Delete"},
                                                                    {GLFW_KEY_RIGHT, "ArrowRight"},
                                                                    {GLFW_KEY_LEFT, "ArrowLeft"},
                                                                    {GLFW_KEY_DOWN, "ArrowDown"},
                                                                    {GLFW_KEY_UP, "ArrowUp"},
                                                                    {GLFW_KEY_PAGE_UP, "PageUp"},
                                                                    {GLFW_KEY_PAGE_DOWN, "PageDown"},
                                                                    {GLFW_KEY_HOME, "Home"},
                                                                    {GLFW_KEY_END, "End"},
                                                                    {GLFW_KEY_CAPS_LOCK, "CapsLock"},
                                                                    {GLFW_KEY_SCROLL_LOCK, "ScrollLock"},
                                                                    {GLFW_KEY_NUM_LOCK, "NumLock"},
                                                                    {GLFW_KEY_LEFT_SHIFT, "ShiftLeft"},
                                                                    {GLFW_KEY_LEFT_CONTROL, "ControlLeft"},
                                                                    {GLFW_KEY_LEFT_ALT, "AltLeft"},
                                                                    {GLFW_KEY_LEFT_SUPER, "MetaLeft"},
                                                                    {GLFW_KEY_RIGHT_SHIFT, "ShiftRight"},
                                                                    {GLFW_KEY_RIGHT_CONTROL, "ControlRight"},
                                                                    {GLFW_KEY_RIGHT_ALT, "AltRight"},
                                                                    {GLFW_KEY_RIGHT_SUPER, "MetaRight"},
                                                                    {GLFW_KEY_KP_ADD, "NumpadAdd"},
                                                                    {GLFW_KEY_KP_SUBTRACT, "NumpadSubtract"},
                                                                    {GLFW_KEY_KP_ENTER, "NumpadEnter"}};
    for (const auto& [code, name] : kSpecial)
        if (code == key) return name;
    return {};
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
    } else {
        applyWindowed();
        state_.fullscreen = false;
        syncFromWindow();
    }
}

void GlfwWindow::show() {
    if (!window_) return;
    glfwShowWindow(window_);
    focused_ = glfwGetWindowAttrib(window_, GLFW_FOCUSED) == GLFW_TRUE;
}

void GlfwWindow::setTitle(std::string_view title) {
    if (window_) { glfwSetWindowTitle(window_, std::string(title).c_str()); }
}

std::vector<WindowEvent> GlfwWindow::takeEvents() { return std::exchange(events_, {}); }

void GlfwWindow::setCursor(WindowCursor shape) {
    if (!window_ || shape == activeCursor_) return;
    activeCursor_ = shape;
    if (shape == WindowCursor::Arrow) {
        glfwSetCursor(window_, nullptr);
        return;
    }
    const auto index = static_cast<size_t>(shape);
    if (index >= cursors_.size()) return;
    if (!cursors_[index]) cursors_[index] = glfwCreateStandardCursor(toGlfwCursor(shape));
    glfwSetCursor(window_, cursors_[index]);
}

void GlfwWindow::setPointerLock(bool locked) {
    if (!window_ || pointerLocked_ == locked) return;
    pointerLocked_ = locked;
    glfwSetInputMode(window_, GLFW_CURSOR, locked ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
    if (glfwRawMouseMotionSupported())
        glfwSetInputMode(window_, GLFW_RAW_MOUSE_MOTION, locked ? GLFW_TRUE : GLFW_FALSE);
}

std::string GlfwWindow::clipboardText() const {
    if (!window_) return {};
    const char* text = glfwGetClipboardString(window_);
    return text ? std::string(text) : std::string{};
}

void GlfwWindow::setClipboardText(std::string_view text) {
    if (window_) glfwSetClipboardString(window_, std::string(text).c_str());
}

std::optional<std::filesystem::path> GlfwWindow::openFileDialog(const FileDialogOptions& options) {
    return window_ ? WindowManager::Platform::showFileDialog(window_, options, false) : std::nullopt;
}

std::optional<std::filesystem::path> GlfwWindow::saveFileDialog(const FileDialogOptions& options) {
    return window_ ? WindowManager::Platform::showFileDialog(window_, options, true) : std::nullopt;
}

glm::vec2 GlfwWindow::windowPosition() const {
    if (!window_ || glfwGetPlatform() == GLFW_PLATFORM_WAYLAND) return {0.f, 0.f};
    int x = 0, y = 0;
    glfwGetWindowPos(window_, &x, &y);
    return {static_cast<float>(x), static_cast<float>(y)};
}

void GlfwWindow::setWindowPosition(glm::vec2 pos) {
    if (!window_ || state_.fullscreen) return;
    state_.x = static_cast<int>(pos.x);
    state_.y = static_cast<int>(pos.y);
    if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND) glfwSetWindowPos(window_, state_.x, state_.y);
}

void GlfwWindow::setWindowSize(glm::vec2 size) {
    if (!window_ || state_.fullscreen || size.x <= 0.f || size.y <= 0.f) return;
    state_.width = static_cast<int>(size.x);
    state_.height = static_cast<int>(size.y);
    glfwSetWindowSize(window_, state_.width, state_.height);
}

bool GlfwWindow::maximized() const { return window_ && glfwGetWindowAttrib(window_, GLFW_MAXIMIZED) == GLFW_TRUE; }

void GlfwWindow::setMaximized(bool enabled) {
    if (!window_ || state_.fullscreen) return;
    if (enabled)
        glfwMaximizeWindow(window_);
    else
        glfwRestoreWindow(window_);
}

NativeWindow GlfwWindow::native() const {
    NativeWindow n = window_ ? WindowManager::Platform::nativeWindow(window_) : NativeWindow{};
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
    if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND) glfwGetWindowPos(window_, &wx, &wy);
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
    if (state_.maximized && monitor && monitorWorkArea(monitor, state_.x, state_.y, state_.width, state_.height))
        return;
    if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND) glfwGetWindowPos(window_, &state_.x, &state_.y);
    glfwGetWindowSize(window_, &state_.width, &state_.height);
}

void GlfwWindow::applyWindowed() {
    if (!window_) return;
    int x = state_.x, y = state_.y, w = state_.width, h = state_.height;
    if (state_.maximized)
        if (auto* mon = monitorByIndex(state_.monitorIndex)) monitorWorkArea(mon, x, y, w, h);
    glfwSetWindowMonitor(window_, nullptr, x, y, w, h, GLFW_DONT_CARE);
    if (state_.maximized) glfwMaximizeWindow(window_);
    glfwFocusWindow(window_);
}

void GlfwWindow::applyFullscreen(GLFWmonitor* monitor) {
    if (!window_ || !monitor) return;
    if (const GLFWvidmode* mode = glfwGetVideoMode(monitor)) {
        glfwSetWindowMonitor(window_, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
        glfwFocusWindow(window_);
    }
}
