#pragma once

#include <SDL3/SDL.h>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "WindowAPI.hpp"

class Sdl3Window final : public WindowAPI {
public:
    Sdl3Window();
    ~Sdl3Window() override;

    Sdl3Window(const Sdl3Window&) = delete;
    Sdl3Window& operator=(const Sdl3Window&) = delete;
    Sdl3Window(Sdl3Window&&) = delete;
    Sdl3Window& operator=(Sdl3Window&&) = delete;

    bool shouldClose() const override;
    void requestClose() override;
    void pollEvents() override;
    std::vector<WindowEvent> takeEvents() override;
    bool focused() const override { return focused_; }

    glm::vec2 windowPosition() const override;
    void setWindowPosition(glm::vec2 pos) override;
    glm::vec2 windowSize() const override;
    void setWindowSize(glm::vec2 size) override;
    glm::vec2 framebufferSize() const override;
    float contentScale() const override;
    bool fullscreen() const override;
    void setFullscreen(bool enabled) override;
    bool maximized() const override;
    void setMaximized(bool enabled) override;
    void minimize() override;
    bool decorated() const override { return state_.decorated; }
    void setDecorated(bool enabled) override;
    bool supportsHitTest() const override { return true; }
    void setHitTest(HitTestCallback cb) override;

    NativeWindow native() const override;
    void show() override;
    void setTitle(std::string_view title) override;
    void setCursor(WindowCursor shape) override;
    void setPointerLock(bool locked) override;
    std::string clipboardText() const override;
    void setClipboardText(std::string_view text) override;
    std::optional<std::filesystem::path> openFileDialog(const FileDialogOptions& options) override;
    std::optional<std::filesystem::path> saveFileDialog(const FileDialogOptions& options) override;

    static std::string_view keyName(SDL_Scancode sc) noexcept;

private:
    void createWindow();
    void handleEvent(const SDL_Event& ev);
    static SDL_HitTestResult SDLCALL sdlHitTest(SDL_Window* win, const SDL_Point* area, void* data);

    std::shared_ptr<SDL_Window> windowOwner_;
    SDL_Window* window_ = nullptr;
    SDL_WindowID windowId_ = 0;
#if defined(__APPLE__)
    SDL_MetalView metalView_ = nullptr;
#endif
    State state_{};
    bool focused_ = false;
    bool shouldClose_ = false;
    bool pointerLocked_ = false;
    glm::vec2 lastCursor_{};
    std::vector<WindowEvent> events_;
    std::array<SDL_Cursor*, 10> cursors_{};
    WindowCursor activeCursor_ = WindowCursor::Arrow;
    HitTestCallback hitTest_;
};
