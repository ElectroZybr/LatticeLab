#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

#include "../MetalLayer.hpp"
#include "Platform.hpp"

namespace Shell::Platform {

void prepareWindow() {}

// The application bundle carries the icon.
void decorateWindow(GLFWwindow*) {}

NativeWindow nativeWindow(GLFWwindow* window) {
    NativeWindow native{};
    native.kind = NativeWindow::Kind::Metal;
    native.window = glfwGetCocoaWindow(window);
    native.extra = glfwMetalLayer(window);
    return native;
}

}
