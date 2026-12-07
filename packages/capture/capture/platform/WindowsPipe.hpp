#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace Capture::Platform {

inline std::optional<std::filesystem::path> findFfmpeg() {
    if (const char* overridePath = std::getenv("LATTICE_FFMPEG"); overridePath && *overridePath) {
        std::filesystem::path candidate(overridePath);
        if (std::filesystem::is_regular_file(candidate)) return candidate;
        return std::nullopt;
    }
    const char* pathEnv = std::getenv("PATH");
    if (!pathEnv) return std::nullopt;
    std::stringstream dirs(pathEnv);
    for (std::string dir; std::getline(dirs, dir, ';');) {
        if (dir.empty()) continue;
        const auto candidate = std::filesystem::path(dir) / "ffmpeg.exe";
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return std::nullopt;
}

class PipeProcess final {
public:
    PipeProcess(const std::filesystem::path& executable, const std::vector<std::string>& args) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE stdinRead = nullptr, stdinWrite = nullptr;
        HANDLE stderrRead = nullptr, stderrWrite = nullptr;
        if (!CreatePipe(&stdinRead, &stdinWrite, &sa, 0) || !SetHandleInformation(stdinWrite, HANDLE_FLAG_INHERIT, 0)) {
            if (stdinRead) CloseHandle(stdinRead);
            if (stdinWrite) CloseHandle(stdinWrite);
            throw std::runtime_error("Failed to create stdin pipe for subprocess");
        }
        if (!CreatePipe(&stderrRead, &stderrWrite, &sa, 0) ||
            !SetHandleInformation(stderrRead, HANDLE_FLAG_INHERIT, 0)) {
            CloseHandle(stdinRead);
            CloseHandle(stdinWrite);
            if (stderrRead) CloseHandle(stderrRead);
            if (stderrWrite) CloseHandle(stderrWrite);
            throw std::runtime_error("Failed to create stderr pipe for subprocess");
        }
        HANDLE nullOut =
            CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

        std::wstring cmdLine = quoteArg(executable.wstring());
        for (const auto& arg : args) {
            cmdLine.push_back(L' ');
            cmdLine.append(quoteArg(toWide(arg)));
        }

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = stdinRead;
        si.hStdOutput = nullOut ? nullOut : stderrWrite;
        si.hStdError = stderrWrite;

        PROCESS_INFORMATION pi{};
        const BOOL ok = CreateProcessW(nullptr, cmdLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                       nullptr, &si, &pi);
        CloseHandle(stdinRead);
        CloseHandle(stderrWrite);
        if (nullOut) CloseHandle(nullOut);
        if (!ok) {
            CloseHandle(stdinWrite);
            CloseHandle(stderrRead);
            throw std::runtime_error("Failed to launch ffmpeg subprocess");
        }
        process_ = pi.hProcess;
        CloseHandle(pi.hThread);
        stdinWrite_ = stdinWrite;
        stderrRead_ = stderrRead;
        stderrReader_ = std::thread([this] { readStderrLoop(); });
    }

    ~PipeProcess() {
        try {
            (void)finish(std::chrono::seconds(5));
        } catch (...) {}
    }

    PipeProcess(const PipeProcess&) = delete;
    PipeProcess& operator=(const PipeProcess&) = delete;

    bool writeAll(const uint8_t* data, size_t size) {
        if (!stdinWrite_) return false;
        size_t offset = 0;
        while (offset < size) {
            DWORD written = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - offset, 1u << 24));
            if (!WriteFile(stdinWrite_, data + offset, chunk, &written, nullptr) || written == 0) return false;
            offset += written;
        }
        return true;
    }

    void closeStdin() {
        if (stdinWrite_) {
            CloseHandle(stdinWrite_);
            stdinWrite_ = nullptr;
        }
    }

    int finish(std::chrono::milliseconds timeout = std::chrono::seconds(30)) {
        closeStdin();
        if (!finished_) {
            finished_ = true;
            if (process_) {
                const DWORD waitMs = static_cast<DWORD>(std::max<int64_t>(0, timeout.count()));
                if (WaitForSingleObject(process_, waitMs) == WAIT_TIMEOUT) {
                    TerminateProcess(process_, 1);
                    WaitForSingleObject(process_, 2000);
                    exitCode_ = -1;
                } else {
                    DWORD code = 1;
                    GetExitCodeProcess(process_, &code);
                    exitCode_ = static_cast<int>(code);
                }
                CloseHandle(process_);
                process_ = nullptr;
            }
        }
        if (stderrReader_.joinable()) stderrReader_.join();
        return exitCode_;
    }

    std::string stderrOutput() const {
        std::lock_guard lock(stderrMutex_);
        return stderrText_;
    }

private:
    static constexpr size_t MaxStderrBytes = 8192;

    static std::wstring toWide(const std::string& utf8) {
        if (utf8.empty()) return {};
        const int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
        std::wstring out(static_cast<size_t>(len), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
        return out;
    }

    static std::wstring quoteArg(const std::wstring& arg) {
        if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
        std::wstring out(1, L'"');
        for (size_t i = 0; i < arg.size(); ++i) {
            size_t slashes = 0;
            while (i < arg.size() && arg[i] == L'\\') {
                ++slashes;
                ++i;
            }
            if (i == arg.size()) {
                out.append(slashes * 2, L'\\');
                break;
            }
            if (arg[i] == L'"') {
                out.append(slashes * 2 + 1, L'\\');
                out.push_back(L'"');
            } else {
                out.append(slashes, L'\\');
                out.push_back(arg[i]);
            }
        }
        out.push_back(L'"');
        return out;
    }

    void readStderrLoop() {
        char buf[1024];
        while (stderrRead_) {
            DWORD read = 0;
            if (!ReadFile(stderrRead_, buf, sizeof(buf), &read, nullptr) || read == 0) break;
            std::lock_guard lock(stderrMutex_);
            stderrText_.append(buf, read);
            if (stderrText_.size() > MaxStderrBytes) stderrText_.erase(0, stderrText_.size() - MaxStderrBytes);
        }
        if (stderrRead_) {
            CloseHandle(stderrRead_);
            stderrRead_ = nullptr;
        }
    }

    HANDLE process_ = nullptr;
    HANDLE stdinWrite_ = nullptr;
    HANDLE stderrRead_ = nullptr;
    bool finished_ = false;
    int exitCode_ = -1;
    mutable std::mutex stderrMutex_;
    std::string stderrText_;
    std::thread stderrReader_;
};

}
