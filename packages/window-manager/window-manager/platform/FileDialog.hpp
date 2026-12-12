#pragma once

// Include only from implementation .cpp files: adapters pull native OS headers.
#if defined(_WIN32)
#include "FileDialogWindows.hpp"
#elif defined(__APPLE__)
#include "FileDialogApple.hpp"
#elif defined(__linux__)
#include "FileDialogLinux.hpp"
#else
#error "WindowManager: no file dialog adapter for this OS"
#endif
