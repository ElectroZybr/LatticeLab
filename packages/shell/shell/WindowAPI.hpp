#pragma once

#include <string>
#include <string_view>
#include <vector>
#include <glm/vec2.hpp>

#include "NativeWindow.hpp"
#include "WindowEvent.hpp"

namespace Input {
struct Keyboard;
struct Mouse;
}

/// Plain window contract: lifecycle, event pump, geometry and native handles.
class WindowAPI {
public:
    struct State {
        std::string_view name = "default";
        bool fullscreen = false;
        bool maximized = false;
        int monitorIndex = 0;
        int x = 160;
        int y = 120;
        int width = 1280;
        int height = 720;
    };

    virtual ~WindowAPI() = default;

    // lifecycle
    virtual bool shouldClose() const = 0;
    virtual void requestClose() = 0;

    // pump
    virtual void pollEvents() = 0;

    // geometry
    virtual glm::vec2 windowSize() const = 0;
    virtual glm::vec2 framebufferSize() const = 0;
    virtual float contentScale() const = 0;
    virtual bool fullscreen() const = 0;
    virtual void setFullscreen(bool enabled) = 0;

    // for GPU surface
    virtual NativeWindow native() const = 0;

    // optional
    virtual void show() = 0;
    virtual void setTitle(std::string_view title) = 0;

    // UI events, cursor, clipboard and window geometry (default no-ops for minimal/headless windows)
    virtual std::vector<WindowEvent> takeEvents() { return {}; }
    virtual void setCursor(WindowCursor) {}
    virtual std::string clipboardText() const { return {}; }
    virtual void setClipboardText(std::string_view) {}
    virtual glm::vec2 windowPosition() const { return {0.f, 0.f}; }
    virtual void setWindowPosition(glm::vec2) {}
    virtual void setWindowSize(glm::vec2) {}
    virtual bool maximized() const { return false; }
    virtual void setMaximized(bool) {}
};
