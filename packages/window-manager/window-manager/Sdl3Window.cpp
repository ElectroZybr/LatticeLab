#include "Sdl3Window.hpp"

#include <SDL3/SDL_metal.h>
#include <algorithm>
#include <format>
#include <mutex>
#include <unordered_map>
#include <utility>

#include <lattice-messages/Messages.hpp>
#include <lattice-tools/Exception.hpp>

#include "platform/FileDialog.hpp"

namespace {

std::mutex sdlMutex;
int sdlRefs = 0;
std::unordered_map<SDL_WindowID, Sdl3Window*> sdlWindows;

bool acquireSdl() {
    std::scoped_lock lock(sdlMutex);
    if (sdlRefs == 0) {
        SDL_SetAppMetadata("LatticeLab", BUILD_VERSION, "LatticeLab");
        SDL_SetHint(SDL_HINT_APP_ID, "LatticeLab");
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return false;
    }
    ++sdlRefs;
    return true;
}

void releaseSdl() {
    std::scoped_lock lock(sdlMutex);
    if (sdlRefs > 0 && --sdlRefs == 0) SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

uint8_t toWindowMods(SDL_Keymod m) noexcept {
    uint8_t out = 0;
    if (m & SDL_KMOD_SHIFT) out |= WindowMod::Shift;
    if (m & SDL_KMOD_CTRL) out |= WindowMod::Ctrl;
    if (m & SDL_KMOD_ALT) out |= WindowMod::Alt;
    if (m & SDL_KMOD_GUI) out |= WindowMod::Super;
    if (m & SDL_KMOD_CAPS) out |= WindowMod::CapsLock;
    if (m & SDL_KMOD_NUM) out |= WindowMod::NumLock;
    return out;
}

int toMouseButton(Uint8 b) noexcept {
    switch (b) {
    case SDL_BUTTON_LEFT: return 0;
    case SDL_BUTTON_RIGHT: return 1;
    case SDL_BUTTON_MIDDLE: return 2;
    case SDL_BUTTON_X1: return 3;
    case SDL_BUTTON_X2: return 4;
    default: return -1;
    }
}

SDL_SystemCursor toSdlCursor(WindowCursor shape) noexcept {
    static constexpr SDL_SystemCursor map[] = {
        SDL_SYSTEM_CURSOR_DEFAULT,     SDL_SYSTEM_CURSOR_TEXT,        SDL_SYSTEM_CURSOR_CROSSHAIR,
        SDL_SYSTEM_CURSOR_POINTER,     SDL_SYSTEM_CURSOR_EW_RESIZE,   SDL_SYSTEM_CURSOR_NS_RESIZE,
        SDL_SYSTEM_CURSOR_NWSE_RESIZE, SDL_SYSTEM_CURSOR_NESW_RESIZE, SDL_SYSTEM_CURSOR_MOVE,
        SDL_SYSTEM_CURSOR_NOT_ALLOWED,
    };
    const auto i = static_cast<size_t>(shape);
    return i < std::size(map) ? map[i] : SDL_SYSTEM_CURSOR_DEFAULT;
}

void pushUtf8Codepoints(std::string_view text, uint8_t mods, std::vector<WindowEvent>& out) {
    for (size_t i = 0; i < text.size();) {
        const auto b0 = static_cast<uint8_t>(text[i]);
        uint32_t cp = 0;
        size_t len = 1;
        if ((b0 & 0x80u) == 0) {
            cp = b0;
        } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < text.size()) {
            cp = ((b0 & 0x1Fu) << 6) | (uint8_t(text[i + 1]) & 0x3Fu);
            len = 2;
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < text.size()) {
            cp = ((b0 & 0x0Fu) << 12) | ((uint8_t(text[i + 1]) & 0x3Fu) << 6) | (uint8_t(text[i + 2]) & 0x3Fu);
            len = 3;
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < text.size()) {
            cp = ((b0 & 0x07u) << 18) | ((uint8_t(text[i + 1]) & 0x3Fu) << 12) | ((uint8_t(text[i + 2]) & 0x3Fu) << 6) |
                 (uint8_t(text[i + 3]) & 0x3Fu);
            len = 4;
        } else {
            ++i;
            continue;
        }
        i += len;
        if (cp >= 32) out.push_back({WindowEvent::Kind::Char, 0, 0, 0, false, false, {}, cp, mods});
    }
}

SDL_WindowID eventWindowId(const SDL_Event& ev) noexcept {
    switch (ev.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: return ev.key.windowID;
    case SDL_EVENT_TEXT_INPUT: return ev.text.windowID;
    case SDL_EVENT_MOUSE_MOTION: return ev.motion.windowID;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: return ev.button.windowID;
    case SDL_EVENT_MOUSE_WHEEL: return ev.wheel.windowID;
    default:
        if (ev.type >= SDL_EVENT_WINDOW_FIRST && ev.type <= SDL_EVENT_WINDOW_LAST) return ev.window.windowID;
        return 0;
    }
}

} // namespace

Sdl3Window::Sdl3Window() { createWindow(); }

void Sdl3Window::createWindow() {
    if (window_) return;
    if (!acquireSdl()) throw Lattice::Exception<Sdl3Window>("Failed to initialize SDL3 video: {}", SDL_GetError());
    SDL_WindowFlags flags =
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_TRANSPARENT;
    if (!state_.decorated) flags |= SDL_WINDOW_BORDERLESS;
    if (state_.fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
    if (state_.maximized) flags |= SDL_WINDOW_MAXIMIZED;
#if defined(__APPLE__)
    flags |= SDL_WINDOW_METAL;
#endif
    const std::string title = std::format("{} {}", state_.name, BUILD_VERSION);
    window_ = SDL_CreateWindow(title.c_str(), state_.width, state_.height, flags);
    if (!window_) {
        const std::string err = SDL_GetError();
        releaseSdl();
        throw Lattice::Exception<Sdl3Window>("Failed to create SDL3 window: {}", err);
    }
    windowId_ = SDL_GetWindowID(window_);
    {
        std::scoped_lock lock(sdlMutex);
        sdlWindows[windowId_] = this;
    }
    windowOwner_ = std::shared_ptr<SDL_Window>(window_, [](SDL_Window* win) {
        SDL_DestroyWindow(win);
        releaseSdl();
    });
    SDL_StartTextInput(window_);
    Lattice::Message::info("Window", "created {}x{} (SDL3)", state_.width, state_.height);
}

Sdl3Window::~Sdl3Window() {
    if (window_) {
        SDL_SetWindowHitTest(window_, nullptr, nullptr);
        SDL_SetCursor(nullptr);
        {
            std::scoped_lock lock(sdlMutex);
            sdlWindows.erase(windowId_);
        }
#if defined(__APPLE__)
        if (metalView_) {
            SDL_Metal_DestroyView(metalView_);
            metalView_ = nullptr;
        }
#endif
        window_ = nullptr;
    }
    for (auto*& cursor : cursors_) {
        if (cursor) {
            SDL_DestroyCursor(cursor);
            cursor = nullptr;
        }
    }
}

bool Sdl3Window::shouldClose() const { return shouldClose_; }
void Sdl3Window::requestClose() { shouldClose_ = true; }

void Sdl3Window::pollEvents() {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT) {
            std::scoped_lock lock(sdlMutex);
            for (auto& [_, win] : sdlWindows) win->shouldClose_ = true;
            continue;
        }
        const SDL_WindowID id = eventWindowId(ev);
        Sdl3Window* target = nullptr;
        if (id != 0) {
            std::scoped_lock lock(sdlMutex);
            if (auto it = sdlWindows.find(id); it != sdlWindows.end()) target = it->second;
        }
        if (target) target->handleEvent(ev);
    }
}

void Sdl3Window::handleEvent(const SDL_Event& ev) {
    const uint8_t mods = toWindowMods(SDL_GetModState());
    switch (ev.type) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: shouldClose_ = true; break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        focused_ = true;
        events_.push_back({WindowEvent::Kind::Focus, 0, 0, 0, true, false, {}, 0, mods});
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        focused_ = false;
        if (pointerLocked_) setPointerLock(false);
        events_.push_back({WindowEvent::Kind::Focus, 0, 0, 0, false, false, {}, 0, mods});
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        if (!pointerLocked_) events_.push_back({WindowEvent::Kind::MouseLeave});
        break;
    case SDL_EVENT_WINDOW_RESIZED:
        if (!fullscreen() && !maximized() && ev.window.data1 > 0 && ev.window.data2 > 0) {
            state_.width = ev.window.data1;
            state_.height = ev.window.data2;
        }
        break;
    case SDL_EVENT_WINDOW_MOVED:
        if (!fullscreen() && !maximized()) {
            state_.x = ev.window.data1;
            state_.y = ev.window.data2;
        }
        break;
    case SDL_EVENT_WINDOW_MAXIMIZED: state_.maximized = true; break;
    case SDL_EVENT_WINDOW_RESTORED: state_.maximized = false; break;
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: state_.fullscreen = true; break;
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: state_.fullscreen = false; break;
    case SDL_EVENT_MOUSE_MOTION:
        if (pointerLocked_)
            lastCursor_ += glm::vec2{ev.motion.xrel, ev.motion.yrel};
        else
            lastCursor_ = {ev.motion.x, ev.motion.y};
        events_.push_back({WindowEvent::Kind::MouseMove, lastCursor_.x, lastCursor_.y, 0, false, false, {}, 0, mods});
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (const int m = toMouseButton(ev.button.button); m >= 0) {
            events_.push_back({WindowEvent::Kind::MouseButton,
                               ev.button.x,
                               ev.button.y,
                               m,
                               ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN,
                               false,
                               {},
                               0,
                               mods});
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        events_.push_back({WindowEvent::Kind::MouseWheel, ev.wheel.x, ev.wheel.y, 0, false, false, {}, 0, mods});
        break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        const uint8_t kmods = toWindowMods(ev.key.mod);
        if (const auto c = keyName(ev.key.scancode); !c.empty()) {
            events_.push_back({WindowEvent::Kind::Key, 0, 0, 0, ev.key.down, ev.key.repeat, c, 0, kmods});
        }
        break;
    }
    case SDL_EVENT_TEXT_INPUT: pushUtf8Codepoints(ev.text.text ? ev.text.text : "", mods, events_); break;
    default: break;
    }
}

std::vector<WindowEvent> Sdl3Window::takeEvents() { return std::exchange(events_, {}); }

glm::vec2 Sdl3Window::windowPosition() const {
    if (!window_) return {0.f, 0.f};
    int x = 0, y = 0;
    SDL_GetWindowPosition(window_, &x, &y);
    return {float(x), float(y)};
}

void Sdl3Window::setWindowPosition(glm::vec2 pos) {
    if (!window_ || fullscreen()) return;
    state_.x = int(pos.x);
    state_.y = int(pos.y);
    SDL_SetWindowPosition(window_, state_.x, state_.y);
}

glm::vec2 Sdl3Window::windowSize() const {
    if (!window_) return {0.f, 0.f};
    int w = 0, h = 0;
    SDL_GetWindowSize(window_, &w, &h);
    return {float(w), float(h)};
}

void Sdl3Window::setWindowSize(glm::vec2 size) {
    if (!window_ || fullscreen() || size.x <= 0.f || size.y <= 0.f) return;
    state_.width = int(size.x);
    state_.height = int(size.y);
    SDL_SetWindowSize(window_, state_.width, state_.height);
}

glm::vec2 Sdl3Window::framebufferSize() const {
    if (!window_) return {0.f, 0.f};
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    return {float(w), float(h)};
}

float Sdl3Window::contentScale() const {
    if (!window_) return 1.f;
    const float s = SDL_GetWindowDisplayScale(window_);
    return s > 0.f ? s : 1.f;
}

bool Sdl3Window::fullscreen() const { return window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN) != 0; }

void Sdl3Window::setFullscreen(bool enabled) {
    if (!window_ || enabled == fullscreen()) return;
    SDL_SetWindowFullscreen(window_, enabled);
    state_.fullscreen = enabled;
}

bool Sdl3Window::maximized() const { return window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) != 0; }

void Sdl3Window::setMaximized(bool enabled) {
    if (!window_ || fullscreen()) return;
    enabled ? SDL_MaximizeWindow(window_) : SDL_RestoreWindow(window_);
    state_.maximized = enabled;
}

void Sdl3Window::minimize() {
    if (window_) SDL_MinimizeWindow(window_);
}

void Sdl3Window::setDecorated(bool enabled) {
    if (state_.decorated == enabled) return;
    state_.decorated = enabled;
    if (window_) SDL_SetWindowBordered(window_, enabled);
}

void Sdl3Window::setHitTest(HitTestCallback cb) {
    hitTest_ = std::move(cb);
    if (window_) SDL_SetWindowHitTest(window_, hitTest_ ? &Sdl3Window::sdlHitTest : nullptr, this);
}

SDL_HitTestResult SDLCALL Sdl3Window::sdlHitTest(SDL_Window*, const SDL_Point* area, void* data) {
    auto* self = static_cast<Sdl3Window*>(data);
    if (!self || !self->hitTest_ || !area || self->pointerLocked_) return SDL_HITTEST_NORMAL;
    switch (self->hitTest_({float(area->x), float(area->y)})) {
    case WindowHit::Normal: return SDL_HITTEST_NORMAL;
    case WindowHit::Draggable: return SDL_HITTEST_DRAGGABLE;
    case WindowHit::ResizeTopLeft: return SDL_HITTEST_RESIZE_TOPLEFT;
    case WindowHit::ResizeTop: return SDL_HITTEST_RESIZE_TOP;
    case WindowHit::ResizeTopRight: return SDL_HITTEST_RESIZE_TOPRIGHT;
    case WindowHit::ResizeRight: return SDL_HITTEST_RESIZE_RIGHT;
    case WindowHit::ResizeBottomRight: return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
    case WindowHit::ResizeBottom: return SDL_HITTEST_RESIZE_BOTTOM;
    case WindowHit::ResizeBottomLeft: return SDL_HITTEST_RESIZE_BOTTOMLEFT;
    case WindowHit::ResizeLeft: return SDL_HITTEST_RESIZE_LEFT;
    }
    return SDL_HITTEST_NORMAL;
}

NativeWindow Sdl3Window::native() const {
    NativeWindow n{};
    if (!window_) return n;
    n.owner = windowOwner_;
    const SDL_PropertiesID props = SDL_GetWindowProperties(window_);
    if (void* wlSurface = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr)) {
        n.kind = NativeWindow::Kind::Wayland;
        n.display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        n.window = wlSurface;
        return n;
    }
    if (void* x11Display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr)) {
        n.kind = NativeWindow::Kind::X11;
        n.display = x11Display;
        n.window = reinterpret_cast<void*>(
            static_cast<uintptr_t>(SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0)));
        return n;
    }
#if defined(_WIN32)
    if (void* hwnd = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)) {
        n.kind = NativeWindow::Kind::Win32;
        n.display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, nullptr);
        n.window = hwnd;
        return n;
    }
#elif defined(__APPLE__)
    if (!metalView_) const_cast<Sdl3Window*>(this)->metalView_ = SDL_Metal_CreateView(window_);
    if (metalView_) {
        n.kind = NativeWindow::Kind::Metal;
        n.window = SDL_Metal_GetLayer(metalView_);
        return n;
    }
#endif
    return n;
}

void Sdl3Window::show() {
    if (!window_) return;
    SDL_ShowWindow(window_);
    focused_ = (SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

void Sdl3Window::setTitle(std::string_view title) {
    if (window_) SDL_SetWindowTitle(window_, std::string(title).c_str());
}

void Sdl3Window::setCursor(WindowCursor shape) {
    if (!window_ || shape == activeCursor_) return;
    activeCursor_ = shape;
    if (shape == WindowCursor::Arrow) {
        SDL_SetCursor(nullptr);
        return;
    }
    const auto idx = static_cast<size_t>(shape);
    if (idx >= cursors_.size()) return;
    if (!cursors_[idx]) cursors_[idx] = SDL_CreateSystemCursor(toSdlCursor(shape));
    if (cursors_[idx]) SDL_SetCursor(cursors_[idx]);
}

void Sdl3Window::setPointerLock(bool locked) {
    if (!window_ || pointerLocked_ == locked) return;
    pointerLocked_ = locked;
    SDL_SetWindowRelativeMouseMode(window_, locked);
}

std::string Sdl3Window::clipboardText() const {
    char* text = SDL_GetClipboardText();
    if (!text) return {};
    std::string out(text);
    SDL_free(text);
    return out;
}

void Sdl3Window::setClipboardText(std::string_view text) { SDL_SetClipboardText(std::string(text).c_str()); }

std::optional<std::filesystem::path> Sdl3Window::openFileDialog(const FileDialogOptions& options) {
    return window_ ? WindowManager::Platform::showFileDialog(nullptr, options, false) : std::nullopt;
}

std::optional<std::filesystem::path> Sdl3Window::saveFileDialog(const FileDialogOptions& options) {
    return window_ ? WindowManager::Platform::showFileDialog(nullptr, options, true) : std::nullopt;
}

std::string_view Sdl3Window::keyName(SDL_Scancode sc) noexcept {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) {
        static constexpr std::array<std::string_view, 26> k{
            "KeyA", "KeyB", "KeyC", "KeyD", "KeyE", "KeyF", "KeyG", "KeyH", "KeyI", "KeyJ", "KeyK", "KeyL", "KeyM",
            "KeyN", "KeyO", "KeyP", "KeyQ", "KeyR", "KeyS", "KeyT", "KeyU", "KeyV", "KeyW", "KeyX", "KeyY", "KeyZ"};
        return k[size_t(sc - SDL_SCANCODE_A)];
    }
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_0) {
        static constexpr std::array<std::string_view, 10> k{"Digit1", "Digit2", "Digit3", "Digit4", "Digit5",
                                                            "Digit6", "Digit7", "Digit8", "Digit9", "Digit0"};
        return k[size_t(sc - SDL_SCANCODE_1)];
    }
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) {
        static constexpr std::array<std::string_view, 12> k{"F1", "F2", "F3", "F4",  "F5",  "F6",
                                                            "F7", "F8", "F9", "F10", "F11", "F12"};
        return k[size_t(sc - SDL_SCANCODE_F1)];
    }
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_0) {
        static constexpr std::array<std::string_view, 10> k{"Numpad1", "Numpad2", "Numpad3", "Numpad4", "Numpad5",
                                                            "Numpad6", "Numpad7", "Numpad8", "Numpad9", "Numpad0"};
        return k[size_t(sc - SDL_SCANCODE_KP_1)];
    }
    static constexpr std::pair<SDL_Scancode, std::string_view> kSpecial[] = {
        {SDL_SCANCODE_SPACE, "Space"},
        {SDL_SCANCODE_APOSTROPHE, "Quote"},
        {SDL_SCANCODE_COMMA, "Comma"},
        {SDL_SCANCODE_MINUS, "Minus"},
        {SDL_SCANCODE_PERIOD, "Period"},
        {SDL_SCANCODE_SLASH, "Slash"},
        {SDL_SCANCODE_SEMICOLON, "Semicolon"},
        {SDL_SCANCODE_EQUALS, "Equal"},
        {SDL_SCANCODE_LEFTBRACKET, "BracketLeft"},
        {SDL_SCANCODE_BACKSLASH, "Backslash"},
        {SDL_SCANCODE_RIGHTBRACKET, "BracketRight"},
        {SDL_SCANCODE_GRAVE, "Backquote"},
        {SDL_SCANCODE_ESCAPE, "Escape"},
        {SDL_SCANCODE_RETURN, "Enter"},
        {SDL_SCANCODE_TAB, "Tab"},
        {SDL_SCANCODE_BACKSPACE, "Backspace"},
        {SDL_SCANCODE_INSERT, "Insert"},
        {SDL_SCANCODE_DELETE, "Delete"},
        {SDL_SCANCODE_RIGHT, "ArrowRight"},
        {SDL_SCANCODE_LEFT, "ArrowLeft"},
        {SDL_SCANCODE_DOWN, "ArrowDown"},
        {SDL_SCANCODE_UP, "ArrowUp"},
        {SDL_SCANCODE_PAGEUP, "PageUp"},
        {SDL_SCANCODE_PAGEDOWN, "PageDown"},
        {SDL_SCANCODE_HOME, "Home"},
        {SDL_SCANCODE_END, "End"},
        {SDL_SCANCODE_CAPSLOCK, "CapsLock"},
        {SDL_SCANCODE_SCROLLLOCK, "ScrollLock"},
        {SDL_SCANCODE_NUMLOCKCLEAR, "NumLock"},
        {SDL_SCANCODE_LSHIFT, "ShiftLeft"},
        {SDL_SCANCODE_LCTRL, "ControlLeft"},
        {SDL_SCANCODE_LALT, "AltLeft"},
        {SDL_SCANCODE_LGUI, "MetaLeft"},
        {SDL_SCANCODE_RSHIFT, "ShiftRight"},
        {SDL_SCANCODE_RCTRL, "ControlRight"},
        {SDL_SCANCODE_RALT, "AltRight"},
        {SDL_SCANCODE_RGUI, "MetaRight"},
        {SDL_SCANCODE_KP_PLUS, "NumpadAdd"},
        {SDL_SCANCODE_KP_MINUS, "NumpadSubtract"},
        {SDL_SCANCODE_KP_ENTER, "NumpadEnter"},
    };
    for (const auto& [code, name] : kSpecial)
        if (code == sc) return name;
    return {};
}
