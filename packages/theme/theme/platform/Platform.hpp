#pragma once

#include <string>
#include <vector>

namespace Theme::Platform {

struct SystemFonts {
    std::vector<std::string> all;
    std::vector<std::string> mono;
    std::string defaultUi;
    std::string defaultMono;
};

/// Discovers installed system font families (`all` and `mono`) and the OS default UI/monospace families.
SystemFonts systemFonts();

}

#if defined(_WIN32)
#include "Windows.hpp"
#elif defined(__APPLE__)
#include "Apple.hpp"
#elif defined(__linux__)
#include "Linux.hpp"
#else
#error "Unsupported platform"
#endif
