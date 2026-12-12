#pragma once

// GLFW must be initialized before calling prepareWindow(), decorateWindow() or nativeWindow().
// Include only from implementation .cpp files: adapters pull native OS headers.
#if defined(_WIN32)
#include "Windows.hpp"
#elif defined(__APPLE__)
#include "Apple.hpp"
#elif defined(__linux__)
#include "Linux.hpp"
#else
#error "WindowManager: no window adapter for this OS"
#endif
