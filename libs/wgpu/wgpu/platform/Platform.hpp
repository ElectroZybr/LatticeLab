#pragma once

// Private to implementation .cpp files: native headers do not reach consumers.
#if defined(_WIN32)
#include "Windows.hpp"
#elif defined(__APPLE__)
#include "Apple.hpp"
#elif defined(__linux__)
#include "Linux.hpp"
#else
#error "Wgpu: no executable path adapter for this OS"
#endif
