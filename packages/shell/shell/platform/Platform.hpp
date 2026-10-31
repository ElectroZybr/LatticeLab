#pragma once

#include "../NativeWindow.hpp"

struct GLFWwindow;

/// What the window needs from its OS; one file per OS (Linux.cpp, Windows.cpp, Apple.cpp),
/// xmake builds the one of the target. GLFW is initialized before any of these.
namespace Shell::Platform {

/// Before the window exists: what the desktop needs to show it (Wayland: a desktop entry with the icon).
void prepareWindow();
/// The created window's icon.
void decorateWindow(GLFWwindow* window);
/// The handles a presentation surface is created from.
NativeWindow nativeWindow(GLFWwindow* window);

}
