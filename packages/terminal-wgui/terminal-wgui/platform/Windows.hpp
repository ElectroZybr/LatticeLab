#pragma once

// Windows: ConPTY pseudo-console with non-blocking PeekNamedPipe reads and clean process teardown.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <lattice-tools/Exception.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace TerminalWgui::Platform {

class Pty;
using Error = Lattice::Exception<Pty>;
constexpr size_t MaxReadPerTick = 64 * 1024;

inline std::wstring widen(std::string_view text) {
    if (text.empty()) return {};
    std::wstring result(MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), result.data(), int(result.size()));
    return result;
}

inline std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    std::string result(WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr),
                       '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), result.data(), int(result.size()), nullptr, nullptr);
    return result;
}

inline std::filesystem::path applicationDirectory() {
    std::wstring filename(32768, L'\0');
    filename.resize(GetModuleFileNameW(nullptr, filename.data(), DWORD(filename.size())));
    return std::filesystem::path(filename).parent_path();
}

inline std::string defaultShell() {
    for (const wchar_t* candidate : {L"pwsh.exe", L"powershell.exe"}) {
        std::wstring found(32768, L'\0');
        const DWORD len = SearchPathW(nullptr, candidate, nullptr, DWORD(found.size()), found.data(), nullptr);
        if (len > 0 && len < found.size()) {
            found.resize(len);
            return narrow(found);
        }
    }
    if (const char* comspec = std::getenv("COMSPEC"); comspec && *comspec) return comspec;
    return "cmd.exe";
}

inline std::wstring quoteWinArg(std::wstring_view arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) return std::wstring(arg);
    std::wstring quoted(1, L'"');
    for (size_t i = 0; i < arg.size(); ++i) {
        size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            ++backslashes;
            ++i;
        }
        if (i == arg.size()) {
            quoted.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
        } else {
            quoted.append(backslashes, L'\\');
            quoted.push_back(arg[i]);
        }
    }
    quoted.push_back(L'"');
    return quoted;
}

class Pty final {
public:
    Pty() = default;
    ~Pty() { close(); }

    Pty(const Pty&) = delete;
    Pty& operator=(const Pty&) = delete;

    void start(const std::string& shell, const std::string& commandLineProgram, const std::vector<std::string>& args,
               const std::string& cwd, uint32_t cols, uint32_t rows) {
        close();
        const std::string program =
            !commandLineProgram.empty() ? commandLineProgram : (shell.empty() ? defaultShell() : shell);

        HANDLE inRead = nullptr, inWrite = nullptr;
        HANDLE outRead = nullptr, outWrite = nullptr;
        if (!CreatePipe(&inRead, &inWrite, nullptr, 0) || !CreatePipe(&outRead, &outWrite, nullptr, 0)) {
            if (inRead) CloseHandle(inRead);
            if (inWrite) CloseHandle(inWrite);
            if (outRead) CloseHandle(outRead);
            if (outWrite) CloseHandle(outWrite);
            throw Error("Failed to create ConPTY pipes: error {}", GetLastError());
        }

        const COORD size{
            static_cast<SHORT>(std::clamp<uint32_t>(cols, 1, 1024)),
            static_cast<SHORT>(std::clamp<uint32_t>(rows, 1, 512)),
        };
        HPCON hpc = nullptr;
        const HRESULT hr = CreatePseudoConsole(size, inRead, outWrite, 0, &hpc);
        CloseHandle(inRead);
        CloseHandle(outWrite);
        if (FAILED(hr)) {
            CloseHandle(inWrite);
            CloseHandle(outRead);
            throw Error("CreatePseudoConsole failed: HRESULT {:#x}", static_cast<uint32_t>(hr));
        }

        SIZE_T attrSize = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
        std::vector<std::byte> attrStorage(attrSize);
        auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrStorage.data());
        if (!InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize) ||
            !UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, hpc, sizeof(hpc), nullptr,
                                       nullptr)) {
            ClosePseudoConsole(hpc);
            CloseHandle(inWrite);
            CloseHandle(outRead);
            throw Error("Failed to initialize ConPTY attributes: error {}", GetLastError());
        }

        std::wstring envBlock = buildEnvironment();
        std::wstring command = quoteWinArg(widen(program));
        for (const auto& arg : args) {
            command.push_back(L' ');
            command.append(quoteWinArg(widen(arg)));
        }
        std::wstring workDir = cwd.empty() ? std::wstring{} : widen(cwd);

        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.lpAttributeList = attrList;
        PROCESS_INFORMATION info{};
        const BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                       EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, envBlock.data(),
                                       workDir.empty() ? nullptr : workDir.c_str(), &startup.StartupInfo, &info);
        DeleteProcThreadAttributeList(attrList);

        if (!ok) {
            const DWORD err = GetLastError();
            ClosePseudoConsole(hpc);
            CloseHandle(inWrite);
            CloseHandle(outRead);
            throw Error("Failed to start command '{}': error {}", program, err);
        }

        CloseHandle(info.hThread);
        hpc_ = hpc;
        inWrite_ = inWrite;
        outRead_ = outRead;
        process_ = info.hProcess;
        exited_ = false;
        exitCode_ = 0;
        cols_ = static_cast<uint32_t>(size.X);
        rows_ = static_cast<uint32_t>(size.Y);
    }

    void write(std::string_view data) {
        if (!inWrite_ || data.empty()) return;
        size_t offset = 0;
        while (offset < data.size()) {
            DWORD written = 0;
            if (!WriteFile(inWrite_, data.data() + offset, static_cast<DWORD>(data.size() - offset), &written,
                           nullptr) ||
                written == 0)
                break;
            offset += written;
        }
    }

    void resize(uint32_t cols, uint32_t rows) {
        const uint32_t clampedCols = std::clamp<uint32_t>(cols, 1, 1024);
        const uint32_t clampedRows = std::clamp<uint32_t>(rows, 1, 512);
        if (clampedCols == cols_ && clampedRows == rows_) return;
        cols_ = clampedCols;
        rows_ = clampedRows;
        if (hpc_) ResizePseudoConsole(hpc_, COORD{static_cast<SHORT>(cols_), static_cast<SHORT>(rows_)});
    }

    std::string read() {
        std::string output;
        if (!outRead_) return output;
        std::array<char, 16384> buffer{};
        while (output.size() < MaxReadPerTick) {
            DWORD available = 0;
            if (!PeekNamedPipe(outRead_, nullptr, 0, nullptr, &available, nullptr)) {
                CloseHandle(outRead_);
                outRead_ = nullptr;
                break;
            }
            if (available == 0) break;
            const size_t want = std::min({size_t(available), buffer.size(), MaxReadPerTick - output.size()});
            DWORD readCount = 0;
            if (!ReadFile(outRead_, buffer.data(), static_cast<DWORD>(want), &readCount, nullptr) || readCount == 0)
                break;
            output.append(buffer.data(), readCount);
        }
        reap();
        return output;
    }

    bool running() {
        reap();
        return process_ != nullptr && !exited_;
    }

    int exitCode() const noexcept { return exitCode_; }

    void close() {
        if (inWrite_) {
            CloseHandle(inWrite_);
            inWrite_ = nullptr;
        }
        if (hpc_) {
            ClosePseudoConsole(hpc_);
            hpc_ = nullptr;
        }
        if (outRead_) {
            CloseHandle(outRead_);
            outRead_ = nullptr;
        }
        if (process_) {
            if (!exited_ && WaitForSingleObject(process_, 10) != WAIT_OBJECT_0) {
                TerminateProcess(process_, 1);
                WaitForSingleObject(process_, 50);
            }
            reap();
            CloseHandle(process_);
            process_ = nullptr;
        }
    }

private:
    static std::wstring buildEnvironment() {
        std::wstring block;
        const std::wstring appDir = applicationDirectory().wstring();
        bool sawPath = false;
        const LPWCH current = GetEnvironmentStringsW();
        for (LPCWSTR entry = current; entry && *entry; entry += wcslen(entry) + 1) {
            std::wstring item(entry);
            if (_wcsnicmp(item.c_str(), L"TERM=", 5) == 0 || _wcsnicmp(item.c_str(), L"COLORTERM=", 10) == 0) continue;
            if (!appDir.empty() && _wcsnicmp(item.c_str(), L"PATH=", 5) == 0) {
                sawPath = true;
                if (item.find(appDir) == std::wstring::npos) item = L"PATH=" + appDir + L";" + item.substr(5);
            }
            block.append(item).push_back(L'\0');
        }
        if (current) FreeEnvironmentStringsW(current);
        if (!sawPath && !appDir.empty()) block.append(L"PATH=" + appDir).push_back(L'\0');
        block.append(L"TERM=xterm-256color").push_back(L'\0');
        block.append(L"COLORTERM=truecolor").push_back(L'\0');
        block.push_back(L'\0');
        return block;
    }

    void reap() {
        if (!process_ || exited_) return;
        if (WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(process_, &code);
            exited_ = true;
            exitCode_ = static_cast<int>(code);
        }
    }

    HPCON hpc_ = nullptr;
    HANDLE inWrite_ = nullptr;
    HANDLE outRead_ = nullptr;
    HANDLE process_ = nullptr;
    bool exited_ = false;
    int exitCode_ = 0;
    uint32_t cols_ = 80;
    uint32_t rows_ = 24;
};

}
