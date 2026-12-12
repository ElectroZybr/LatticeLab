#pragma once

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

#include "MetalLayer.hpp"
#include "../NativeWindow.hpp"
#include "../WindowEvent.hpp"

namespace WindowManager::Platform {

inline void prepareWindow() {}

// The application bundle carries the icon.
inline void decorateWindow(GLFWwindow*) {}

inline void startSystemMove(GLFWwindow* window) { wmStartSystemMove(window); }
inline void startSystemResize(GLFWwindow*, WindowEdge) {}

inline NativeWindow nativeWindow(GLFWwindow* window) {
    NativeWindow native{};
    native.kind = NativeWindow::Kind::Metal;
    native.window = glfwGetCocoaWindow(window);
    native.extra = glfwMetalLayer(window);
    return native;
}

}
