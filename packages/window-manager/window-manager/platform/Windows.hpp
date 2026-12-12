#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include "../NativeWindow.hpp"
#include "../WindowEvent.hpp"

namespace WindowManager::Platform {

inline void prepareWindow() {}

// The icon is resource 101 of the executable.
inline void decorateWindow(GLFWwindow* window) {
    HWND hwnd = glfwGetWin32Window(window);
    if (!hwnd) return;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    if (auto big =
            static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON, 256, 256, LR_DEFAULTCOLOR)))
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big));
    if (auto small =
            static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(101), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR)))
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small));
}

inline void startSystemMove(GLFWwindow* window) {
    if (HWND hwnd = window ? glfwGetWin32Window(window) : nullptr) {
        ReleaseCapture();
        SendMessageW(hwnd, WM_SYSCOMMAND, SC_MOVE | 0x0002, 0);
    }
}

inline void startSystemResize(GLFWwindow* window, WindowEdge edge) {
    HWND hwnd = window ? glfwGetWin32Window(window) : nullptr;
    if (!hwnd) return;
    static constexpr WPARAM kEdges[] = {1, 2, 3, 6, 4, 5, 7, 8}; // WMSZ_LEFT..WMSZ_BOTTOMRIGHT
    ReleaseCapture();
    SendMessageW(hwnd, WM_SYSCOMMAND, SC_SIZE + kEdges[static_cast<size_t>(edge)], 0);
}

inline NativeWindow nativeWindow(GLFWwindow* window) {
    NativeWindow native{};
    native.kind = NativeWindow::Kind::Win32;
    native.window = glfwGetWin32Window(window);
    native.extra = GetModuleHandleW(nullptr);
    return native;
}

}
