#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "WindowEvent.hpp"
#include <glm/vec2.hpp>

#include "NativeWindow.hpp"

struct FileDialogOptions {
    std::string title;
    std::filesystem::path defaultPath;
    std::vector<std::string> filters;
};

/// Plain window contract: lifecycle, event pump, geometry, chrome, cursor, clipboard and native handles.
class WindowAPI {
public:
    struct State {
        std::string_view name = "default";
        bool fullscreen = false;
        bool maximized = false;
        bool decorated = false;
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
    virtual std::vector<WindowEvent> takeEvents() { return {}; }
    virtual bool focused() const { return false; }

    // geometry & chrome
    virtual glm::vec2 windowPosition() const { return {0.f, 0.f}; }
    virtual void setWindowPosition(glm::vec2) {}
    virtual glm::vec2 windowSize() const = 0;
    virtual void setWindowSize(glm::vec2) {}
    virtual glm::vec2 framebufferSize() const = 0;
    virtual float contentScale() const = 0;
    virtual bool fullscreen() const = 0;
    virtual void setFullscreen(bool enabled) = 0;
    virtual bool maximized() const { return false; }
    virtual void setMaximized(bool) {}
    virtual void minimize() {}
    virtual bool decorated() const { return false; }
    virtual void setDecorated(bool) {}
    virtual bool supportsHitTest() const { return false; }
    using HitTestCallback = std::function<WindowHit(glm::vec2)>;
    virtual void setHitTest(HitTestCallback) {}
    virtual void startSystemMove() {}
    virtual void startSystemResize(WindowEdge) {}

    // for GPU surface
    virtual NativeWindow native() const = 0;

    // cursor, clipboard, dialogs
    virtual void show() = 0;
    virtual void setTitle(std::string_view title) = 0;
    virtual void setCursor(WindowCursor) {}
    virtual void setPointerLock(bool) {}
    virtual std::string clipboardText() const { return {}; }
    virtual void setClipboardText(std::string_view) {}
    virtual std::optional<std::filesystem::path> openFileDialog(const FileDialogOptions&) { return {}; }
    virtual std::optional<std::filesystem::path> saveFileDialog(const FileDialogOptions&) { return {}; }
};
