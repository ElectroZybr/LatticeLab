#pragma once

// The adapter of this OS; included from .cpp files only: <windows.h> stays out of the headers.
#if defined(_WIN32)
#include "Windows.hpp"
#elif defined(__linux__) || defined(__APPLE__)
#include "Posix.hpp"
#else
#error "Nodes: no platform adapter for this OS"
#endif
