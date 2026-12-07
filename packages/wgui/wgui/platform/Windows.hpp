#pragma once

// Windows: CreateProcessW without a console window; paths are converted at this boundary.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <filesystem>
#include <lattice-tools/Exception.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Wgui::Platform {

inline std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    std::wstring result(MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), result.data(), int(result.size()));
    return result;
}

inline std::filesystem::path applicationDirectory() {
    std::wstring filename(32768, L'\0');
    filename.resize(GetModuleFileNameW(nullptr, filename.data(), DWORD(filename.size())));
    return std::filesystem::path(filename).parent_path();
}

inline std::optional<std::filesystem::path> findExecutable(const std::string& name) {
    std::wstring found(32768, L'\0');
    const DWORD size = SearchPathW(nullptr, widen(name).c_str(), L".exe", DWORD(found.size()), found.data(), nullptr);
    if (size == 0 || size >= found.size()) return std::nullopt;
    found.resize(size);
    return std::filesystem::path(found);
}

class Process final {
public:
    Process(const std::filesystem::path& program, const std::vector<std::string>& arguments,
            const std::vector<std::pair<std::string, std::string>>& environment) {
        std::wstring block;
        const LPWCH current = GetEnvironmentStringsW();
        for (LPCWSTR entry = current; *entry; entry += wcslen(entry) + 1) block.append(entry).push_back(L'\0');
        FreeEnvironmentStringsW(current);
        for (const auto& [key, value] : environment) block.append(widen(key + "=" + value)).push_back(L'\0');
        block.push_back(L'\0');
        std::wstring command = L"\"" + program.wstring() + L"\"";
        for (const auto& argument : arguments) command += L" \"" + widen(argument) + L"\"";
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION information{};
        if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, block.data(), nullptr, &startup,
                            &information))
            throw Lattice::Exception<Process>("Could not start {}: error {}", program.string(), GetLastError());
        CloseHandle(information.hThread);
        process_ = information.hProcess;
    }

    ~Process() {
        if (running()) {
            TerminateProcess(process_, 1);
            WaitForSingleObject(process_, INFINITE);
        }
        CloseHandle(process_);
    }

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    int pid() const noexcept { return static_cast<int>(GetProcessId(process_)); }

    bool running() {
        if (WaitForSingleObject(process_, 0) != WAIT_OBJECT_0) return true;
        DWORD code = 0;
        GetExitCodeProcess(process_, &code);
        exitCode_ = int(code);
        return false;
    }

    void terminate() noexcept { TerminateProcess(process_, 0); }

    int exitCode() const noexcept { return exitCode_; }

private:
    HANDLE process_ = nullptr;
    int exitCode_ = 0;
};

}
