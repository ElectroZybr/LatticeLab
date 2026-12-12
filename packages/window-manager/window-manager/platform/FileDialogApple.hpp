#pragma once
#include "MetalLayer.hpp"
#include "../WindowAPI.hpp"

namespace WindowManager::Platform {
inline std::optional<std::filesystem::path> showFileDialog(GLFWwindow* w, const FileDialogOptions& o, bool s) {
    return glfwShowFileDialog(w, o, s);
}
} // namespace WindowManager::Platform
