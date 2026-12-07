#pragma once

#if defined(_WIN32)
#include "WindowsPipe.hpp"
#elif defined(__unix__) || defined(__APPLE__)
#include "PosixPipe.hpp"
#else
#error "Capture: no pipe process adapter for this OS"
#endif
