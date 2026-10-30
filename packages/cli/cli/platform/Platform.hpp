#pragma once

// The adapter of this OS: Console::Platform::RawTerminal with enter(), leave(), readByte().
// The only place with OS macros; included only from LocalTerminal.cpp, since adapters pull system headers.

namespace Console::Platform {

/// readByte(): no byte within the timeout.
constexpr int NoInput = -1;
/// readByte(): stdin is closed.
constexpr int EndOfInput = -2;

}

#if defined(_WIN32)
#include "Windows.hpp"
#elif defined(__unix__) || defined(__APPLE__)
#include "Posix.hpp"
#else
#error "CLI: no terminal adapter for this OS"
#endif
