#pragma once

#include <filesystem>
#include <string>
#include <unistd.h>

namespace Wgpu::Platform {

inline std::filesystem::path executableDirectory() {
    std::string buffer(256, '\0');
    for (;;) {
        const auto size = readlink("/proc/self/exe", buffer.data(), buffer.size());
        if (size < 0) return {};
        if (static_cast<size_t>(size) < buffer.size()) {
            buffer.resize(static_cast<size_t>(size));
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
}

}
