#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace Console::Platform {

inline std::wstring widenAttach(std::string_view text) {
    if (text.empty()) return {};
    std::wstring result(MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), result.data(), int(result.size()));
    return result;
}

inline std::string narrowAttach(std::wstring_view text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), result.data(), size, nullptr, nullptr);
    return result;
}

inline std::string defaultSocketAddress() {
    return "\\\\.\\pipe\\latticelab-cli-" + std::to_string(GetCurrentProcessId());
}

inline void setEnv(const char* name, const std::string& value) { _putenv_s(name, value.c_str()); }

inline void unsetEnvIf(const char* name, const std::string& expected) {
    if (const char* current = std::getenv(name); current && expected == current) _putenv_s(name, "");
}

inline std::pair<uint16_t, uint16_t> terminalSize() {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
        const auto cols = static_cast<uint16_t>(std::max<int>(1, info.srWindow.Right - info.srWindow.Left + 1));
        const auto rows = static_cast<uint16_t>(std::max<int>(1, info.srWindow.Bottom - info.srWindow.Top + 1));
        return {cols, rows};
    }
    return {80, 24};
}

class AttachConnection final {
public:
    explicit AttachConnection(HANDLE pipe) : pipe_(pipe) {}
    ~AttachConnection() { close(); }

    AttachConnection(const AttachConnection&) = delete;
    AttachConnection& operator=(const AttachConnection&) = delete;

    bool valid() const noexcept { return pipe_ != INVALID_HANDLE_VALUE && !closed_; }
    bool closed() const noexcept { return closed_ || pipe_ == INVALID_HANDLE_VALUE; }

    int read(void* dst, size_t maxBytes) {
        if (closed_ || pipe_ == INVALID_HANDLE_VALUE) return -1;
        DWORD available = 0;
        if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr)) {
            closed_ = true;
            return -1;
        }
        if (available == 0) return 0;
        DWORD readBytes = 0;
        if (!ReadFile(pipe_, dst, static_cast<DWORD>(std::min<size_t>(available, maxBytes)), &readBytes, nullptr) ||
            readBytes == 0) {
            closed_ = true;
            return -1;
        }
        return static_cast<int>(readBytes);
    }

    bool waitReadable(int timeoutMs) {
        if (closed_ || pipe_ == INVALID_HANDLE_VALUE) return false;
        const auto step = std::min(timeoutMs, 10);
        for (int waited = 0; waited < timeoutMs; waited += step) {
            DWORD available = 0;
            if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr)) {
                closed_ = true;
                return true;
            }
            if (available > 0) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(step));
        }
        return false;
    }

    bool writeAll(std::string_view data) {
        if (closed_ || pipe_ == INVALID_HANDLE_VALUE) return false;
        writeBuf_.append(data);
        return flush();
    }

    bool flush() {
        if (closed_ || pipe_ == INVALID_HANDLE_VALUE) return false;
        size_t offset = 0;
        while (offset < writeBuf_.size()) {
            DWORD written = 0;
            if (!WriteFile(pipe_, writeBuf_.data() + offset, static_cast<DWORD>(writeBuf_.size() - offset), &written,
                           nullptr) ||
                written == 0) {
                closed_ = true;
                writeBuf_.clear();
                return false;
            }
            offset += written;
        }
        writeBuf_.clear();
        return true;
    }

    void close() {
        writeBuf_.clear();
        if (pipe_ != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
        closed_ = true;
    }

    int waitInputOrSocket(int timeoutMs) {
        if (closed_ || pipe_ == INVALID_HANDLE_VALUE) return 2;
        DWORD available = 0;
        if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr)) {
            closed_ = true;
            return 2;
        }
        if (available > 0) return 2;
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(timeoutMs, 5)));
        return 1 | 2;
    }

private:
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    bool closed_ = false;
    std::string writeBuf_;
};

class AttachListener final {
public:
    explicit AttachListener(std::string address) : address_(std::move(address)) {
        if (address_.empty()) address_ = defaultSocketAddress();
        event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        arm();
    }

    ~AttachListener() {
        if (pending_ != INVALID_HANDLE_VALUE) CloseHandle(pending_);
        if (event_) CloseHandle(event_);
    }

    AttachListener(const AttachListener&) = delete;
    AttachListener& operator=(const AttachListener&) = delete;

    bool listening() const noexcept { return pending_ != INVALID_HANDLE_VALUE; }
    const std::string& address() const noexcept { return address_; }

    std::unique_ptr<AttachConnection> accept() {
        if (pending_ == INVALID_HANDLE_VALUE) return nullptr;
        DWORD unused = 0;
        if (!connectedImmediate_ && !GetOverlappedResult(pending_, &overlapped_, &unused, FALSE)) return nullptr;
        HANDLE client = pending_;
        pending_ = INVALID_HANDLE_VALUE;
        connectedImmediate_ = false;
        arm();
        return std::make_unique<AttachConnection>(client);
    }

private:
    void arm() {
        if (!event_) return;
        ResetEvent(event_);
        overlapped_ = {};
        overlapped_.hEvent = event_;
        const std::wstring wide = widenAttach(address_);
        pending_ = CreateNamedPipeW(wide.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, PIPE_UNLIMITED_INSTANCES, 65536,
                                    65536, 0, nullptr);
        if (pending_ == INVALID_HANDLE_VALUE) return;
        if (ConnectNamedPipe(pending_, &overlapped_)) {
            connectedImmediate_ = true;
        } else {
            const DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connectedImmediate_ = true;
            } else if (err != ERROR_IO_PENDING) {
                CloseHandle(pending_);
                pending_ = INVALID_HANDLE_VALUE;
            }
        }
    }

    std::string address_;
    HANDLE pending_ = INVALID_HANDLE_VALUE;
    HANDLE event_ = nullptr;
    OVERLAPPED overlapped_{};
    bool connectedImmediate_ = false;
};

inline std::unique_ptr<AttachConnection> connectAttach(const std::string& address) {
    if (address.empty()) return nullptr;
    const std::wstring wide = widenAttach(address);
    HANDLE pipe = CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return nullptr;
    return std::make_unique<AttachConnection>(pipe);
}

inline std::vector<std::string> discoverSockets() {
    std::vector<std::string> found;
    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileW(L"\\\\.\\pipe\\latticelab-cli-*", &data);
    if (handle == INVALID_HANDLE_VALUE) return found;
    do {
        const std::string address = "\\\\.\\pipe\\" + narrowAttach(data.cFileName);
        if (auto probe = connectAttach(address)) found.push_back(address);
    } while (FindNextFileW(handle, &data));
    FindClose(handle);
    std::sort(found.begin(), found.end());
    return found;
}

}
