#pragma once

#if defined(__APPLE__)
#include "ModKeyApple.hpp"
#elif defined(__linux__)
#include "ModKeyLinux.hpp"
#elif defined(_WIN32)
#include "ModKeyWindows.hpp"
#else
#error "WindowManager: no primary modifier mapping for this OS"
#endif
