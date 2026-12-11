#pragma once

// Windows: console modes and UTF-8 code pages; key records become the bytes a VT terminal sends,
// so the decoder is shared with POSIX. A pipe or a file on stdin is read as bytes.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <format>
#include <string>
#include <thread>

namespace Console::Platform {

inline void installResizeHandler(std::atomic<bool>&) {}

class RawTerminal {
public:
    RawTerminal()
        : input_(GetStdHandle(STD_INPUT_HANDLE)), output_(GetStdHandle(STD_OUTPUT_HANDLE)),
          inputType_(GetFileType(input_)) {
        DWORD mode = 0;
        consoleInput_ = GetConsoleMode(input_, &mode) != 0;
    }

    /// Raw input when stdin and stdout are a console; false — plain lines, nothing changed.
    bool enter() {
        if (!GetConsoleMode(input_, &inputMode_) || !GetConsoleMode(output_, &outputMode_)) return false;
        inputCodePage_ = GetConsoleCP();
        outputCodePage_ = GetConsoleOutputCP();
        SetConsoleMode(input_, inputMode_ & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT));
        SetConsoleMode(output_, outputMode_ | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        SetConsoleCP(CP_UTF8);
        SetConsoleOutputCP(CP_UTF8);
        configured_ = true;
        return true;
    }

    void leave() {
        if (!configured_) return;
        SetConsoleMode(input_, inputMode_);
        SetConsoleMode(output_, outputMode_);
        SetConsoleCP(inputCodePage_);
        SetConsoleOutputCP(outputCodePage_);
        configured_ = false;
    }

    /// The next input byte as a VT terminal sends it, or NoInput / EndOfInput.
    int readByte(int timeoutMs) {
        if (pending_.empty() && !fill(timeoutMs)) return closed_ ? EndOfInput : NoInput;
        const unsigned char byte = pending_.front();
        pending_.pop_front();
        return byte;
    }

private:
    bool fill(int timeoutMs) {
        if (closed_) return false;
        if (!consoleInput_ && inputType_ != FILE_TYPE_PIPE) return readAvailable(4096);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (true) {
            if (consoleInput_ ? readConsole() : readPipe()) return true;
            if (closed_) return false;
            const auto left =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0) return false;
            if (consoleInput_)
                WaitForSingleObject(input_, DWORD(left.count()));
            else
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    bool readAvailable(DWORD size) {
        std::string buffer(size, '\0');
        DWORD count = 0;
        if (!ReadFile(input_, buffer.data(), size, &count, nullptr) || count == 0) {
            closed_ = true;
            return false;
        }
        pending_.insert(pending_.end(), buffer.begin(), buffer.begin() + count);
        return true;
    }

    bool readPipe() {
        DWORD available = 0;
        if (!PeekNamedPipe(input_, nullptr, 0, nullptr, &available, nullptr)) {
            closed_ = true;
            return false;
        }
        return available != 0 && readAvailable(std::min<DWORD>(available, 4096));
    }

    bool readConsole() {
        DWORD events = 0;
        if (!GetNumberOfConsoleInputEvents(input_, &events) || events == 0) return false;
        INPUT_RECORD records[64];
        DWORD count = 0;
        if (!ReadConsoleInputW(input_, records, std::min<DWORD>(events, 64), &count)) return false;
        for (DWORD i = 0; i < count; ++i) {
            const auto& record = records[i];
            if (record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) continue;
            const std::string bytes = keyBytes(record.Event.KeyEvent);
            for (WORD repeat = 0; repeat < std::max<WORD>(record.Event.KeyEvent.wRepeatCount, 1); ++repeat)
                pending_.insert(pending_.end(), bytes.begin(), bytes.end());
        }
        return !pending_.empty();
    }

    /// A key as xterm encodes it: CSI with modifiers + 1 for named keys, ESC before Alt+character.
    std::string keyBytes(const KEY_EVENT_RECORD& key) {
        const DWORD state = key.dwControlKeyState;
        const bool ctrl = state & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED);
        const bool alt = state & LEFT_ALT_PRESSED;
        const int modifiers = (state & SHIFT_PRESSED ? 1 : 0) | (alt ? 2 : 0) | (ctrl ? 4 : 0);
        const auto csi = [&](char final, int number = 1) {
            if (modifiers == 0)
                return number == 1 ? std::format("\033[{}", final) : std::format("\033[{}{}", number, final);
            return std::format("\033[{};{}{}", number, modifiers + 1, final);
        };
        switch (key.wVirtualKeyCode) {
        case VK_UP: return csi('A');
        case VK_DOWN: return csi('B');
        case VK_RIGHT: return csi('C');
        case VK_LEFT: return csi('D');
        case VK_HOME: return csi('H');
        case VK_END: return csi('F');
        case VK_INSERT: return csi('~', 2);
        case VK_DELETE: return csi('~', 3);
        case VK_PRIOR: return csi('~', 5);
        case VK_NEXT: return csi('~', 6);
        case VK_BACK: return std::string(alt ? "\033" : "") + char(ctrl ? 8 : 127);
        case VK_TAB:
            if (state & SHIFT_PRESSED) return "\033[Z";
            break;
        case VK_SPACE:
            if (ctrl) return std::string(1, '\0');
            break;
        default:
            if (key.wVirtualKeyCode >= VK_F1 && key.wVirtualKeyCode <= VK_F4)
                return std::format("\033O{}", char('P' + key.wVirtualKeyCode - VK_F1));
            if (key.wVirtualKeyCode >= VK_F5 && key.wVirtualKeyCode <= VK_F12) {
                constexpr int Codes[] = {15, 17, 18, 19, 20, 21, 23, 24};
                return csi('~', Codes[key.wVirtualKeyCode - VK_F5]);
            }
        }
        const wchar_t unit = key.uChar.UnicodeChar;
        if (unit == 0) return {};
        if (IS_HIGH_SURROGATE(unit)) {
            highSurrogate_ = unit;
            return {};
        }
        const wchar_t units[2] = {highSurrogate_, unit};
        const bool pair = IS_LOW_SURROGATE(unit) && highSurrogate_ != 0;
        highSurrogate_ = 0;
        char utf8[8];
        const int size = WideCharToMultiByte(CP_UTF8, 0, pair ? units : units + 1, pair ? 2 : 1, utf8, sizeof(utf8),
                                             nullptr, nullptr);
        return std::string(alt ? "\033" : "") + std::string(utf8, size_t(std::max(size, 0)));
    }

    HANDLE input_;
    HANDLE output_;
    DWORD inputType_;
    bool consoleInput_ = false;
    DWORD inputMode_ = 0;
    DWORD outputMode_ = 0;
    UINT inputCodePage_ = 0;
    UINT outputCodePage_ = 0;
    bool configured_ = false;
    bool closed_ = false;
    wchar_t highSurrogate_ = 0;
    std::deque<char> pending_;
};

}
