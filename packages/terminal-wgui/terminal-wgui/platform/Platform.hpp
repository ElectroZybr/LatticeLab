#pragma once

#if defined(_WIN32)
#include "Windows.hpp"
#elif defined(__linux__) || defined(__APPLE__)
#include "Posix.hpp"
#else
#error "Unsupported platform for Terminal-wgui PTY"
#endif
