#pragma once

#include <GLFW/glfw3.h>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "WindowAPI.hpp"

class GlfwKeyboard;
class GlfwMouse;

class GlfwWindow final : public WindowAPI {
public:
    GlfwWindow(GlfwKeyboard& keyboard, GlfwMouse& mouse);

    ~GlfwWindow() override;

    GlfwWindow(const GlfwWindow&) = delete;
    GlfwWindow& operator=(const GlfwWindow&) = delete;

    GlfwWindow(GlfwWindow&&) = delete;
    GlfwWindow& operator=(GlfwWindow&&) = delete;

    // WindowAPI
    bool shouldClose() const override;
    void requestClose() override;
    void pollEvents() override;

    glm::vec2 windowSize() const override;
    glm::vec2 framebufferSize() const override;
    float contentScale() const override;
    bool fullscreen() const override;
    void setFullscreen(bool enabled) override;

    NativeWindow native() const override;
    void show() override;
    void setTitle(std::string_view title) override;

    std::vector<WindowEvent> takeEvents() override;
    void setCursor(WindowCursor shape) override;
    std::string clipboardText() const override;
    void setClipboardText(std::string_view text) override;
    glm::vec2 windowPosition() const override;
    void setWindowPosition(glm::vec2 pos) override;
    void setWindowSize(glm::vec2 size) override;
    bool maximized() const override;
    void setMaximized(bool enabled) override;

private:
    void createWindow();
    void setupCallbacks();
    void syncFromWindow();
    GLFWmonitor* currentMonitor() const;
    GLFWmonitor* monitorByIndex(int index) const;
    int monitorIndex(GLFWmonitor* monitor) const;
    void applyWindowed();
    void applyFullscreen(GLFWmonitor* monitor);

    GlfwKeyboard* keyboard_;
    GlfwMouse* mouse_;
    std::shared_ptr<GLFWwindow> windowOwner_;
    GLFWwindow* window_ = nullptr;
    State state_{};
    std::vector<WindowEvent> events_;
    uint8_t lastMods_ = 0;
    std::array<GLFWcursor*, 10> cursors_{};
    WindowCursor activeCursor_ = WindowCursor::Arrow;
};
