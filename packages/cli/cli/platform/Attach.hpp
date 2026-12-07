#pragma once

// OS adapter for local CLI attach sockets/pipes; included only from AttachServer.cpp and lcli/main.cpp.

#if defined(_WIN32)
#include "AttachWindows.hpp"
#elif defined(__unix__) || defined(__APPLE__)
#include "AttachPosix.hpp"
#else
#error "CLI: no attach IPC adapter for this OS"
#endif
