#pragma once

// The adapter of this OS: applicationDirectory(), findExecutable() and Process with running(), terminate(), exitCode().
// The only place with OS macros; included only from Workspace.cpp, since adapters pull system headers.

#if defined(_WIN32)
#include "Windows.hpp"
#elif defined(__unix__) || defined(__APPLE__)
#include "Posix.hpp"
#else
#error "Wgui: no process adapter for this OS"
#endif
