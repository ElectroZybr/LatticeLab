#pragma once

#include <GLFW/glfw3.h>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "WindowAPI.hpp"

class GlfwWindow final : public WindowAPI {
public:
    GlfwWindow();
    ~GlfwWindow() override;

    GlfwWindow(const GlfwWindow&) = delete;
    GlfwWindow& operator=(const GlfwWindow&) = delete;
    GlfwWindow(GlfwWindow&&) = delete;
    GlfwWindow& operator=(GlfwWindow&&) = delete;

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
    void startSystemMove() override;
    void startSystemResize(WindowEdge edge) override;

    NativeWindow native() const override;
    void show() override;
    void setTitle(std::string_view title) override;
    void setCursor(WindowCursor shape) override;
    void setPointerLock(bool locked) override;
    std::string clipboardText() const override;
    void setClipboardText(std::string_view text) override;
    std::optional<std::filesystem::path> openFileDialog(const FileDialogOptions& options) override;
    std::optional<std::filesystem::path> saveFileDialog(const FileDialogOptions& options) override;

    static std::string_view keyName(int glfwKey) noexcept;

private:
    void createWindow();
    void setupCallbacks();
    void syncFromWindow();
    GLFWmonitor* currentMonitor() const;
    GLFWmonitor* monitorByIndex(int index) const;
    int monitorIndex(GLFWmonitor* monitor) const;
    void applyWindowed();
    void applyFullscreen(GLFWmonitor* monitor);

    std::shared_ptr<GLFWwindow> windowOwner_;
    GLFWwindow* window_ = nullptr;
    State state_{};
    bool focused_ = false;
    bool pointerLocked_ = false;
    std::vector<WindowEvent> events_;
    uint8_t lastMods_ = 0;
    std::array<GLFWcursor*, 10> cursors_{};
    WindowCursor activeCursor_ = WindowCursor::Arrow;
};
