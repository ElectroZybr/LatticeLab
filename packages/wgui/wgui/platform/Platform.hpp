#pragma once

// The adapter of this OS: applicationDirectory(), findExecutable(), startPlacement() and Process with pid(), running(),
// terminate(), exitCode(). The only place with OS macros; included only from Workspace.cpp, since adapters pull system
// headers.

#if defined(_WIN32)
#include "Windows.hpp"
#elif defined(__unix__) || defined(__APPLE__)
#include "Posix.hpp"
#else
#error "Wgui: no process adapter for this OS"
#endif

#include "Placement.hpp"

namespace Wgui::Platform {
#if defined(__linux__)
std::unique_ptr<Placement> startPlacement(const std::filesystem::path& script, int pid, PlacementCallbacks callbacks);
#else
inline std::unique_ptr<Placement> startPlacement(const std::filesystem::path&, int, PlacementCallbacks) {
    return nullptr;
}
#endif
}
