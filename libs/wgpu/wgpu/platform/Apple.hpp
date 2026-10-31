#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <mach-o/dyld.h>

namespace Wgpu::Platform {

inline std::filesystem::path executableDirectory() {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) != 0) return {};
    return std::filesystem::weakly_canonical(buffer.c_str()).parent_path();
}

}
