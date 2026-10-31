#pragma once

#include <stdexcept>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace Nodes::Platform {

/// The name of this machine, as the OS knows it; UTF-8.
inline std::string hostname() {
    DWORD size = 0;
    GetComputerNameExW(ComputerNameDnsHostname, nullptr, &size);
    std::wstring wide(size, L'\0');
    if (!size || !GetComputerNameExW(ComputerNameDnsHostname, wide.data(), &size))
        throw std::runtime_error("the name of this machine is unknown");
    wide.resize(size);
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string name(size_t(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), name.data(), bytes, nullptr, nullptr);
    return name;
}

}
