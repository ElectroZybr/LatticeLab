#pragma once

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

#include "MetalLayer.hpp"
#include "../NativeWindow.hpp"

namespace Shell::Platform {

inline void prepareWindow() {}

// The application bundle carries the icon.
inline void decorateWindow(GLFWwindow*) {}

inline NativeWindow nativeWindow(GLFWwindow* window) {
    NativeWindow native{};
    native.kind = NativeWindow::Kind::Metal;
    native.window = glfwGetCocoaWindow(window);
    native.extra = glfwMetalLayer(window);
    return native;
}

}
