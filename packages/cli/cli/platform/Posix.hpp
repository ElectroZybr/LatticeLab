#pragma once

// Linux and macOS: termios raw mode, poll() on stdin.

#include <atomic>
#include <csignal>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

namespace Console::Platform {

namespace detail {
inline std::atomic<std::atomic<bool>*> gResizeFlag{nullptr};

inline void handleWinch(int) {
    if (auto* flag = gResizeFlag.load(std::memory_order_relaxed)) flag->store(true, std::memory_order_relaxed);
}
} // namespace detail

inline void installResizeHandler(std::atomic<bool>& resized) {
    detail::gResizeFlag.store(&resized, std::memory_order_relaxed);
    std::signal(SIGPIPE, SIG_IGN);
    struct sigaction sa{};
    sa.sa_handler = detail::handleWinch;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGWINCH, &sa, nullptr);
}

class RawTerminal {
public:
    /// Raw input when stdin and stdout are a terminal; false — plain lines, nothing changed.
    bool enter() {
        if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return false;
        if (tcgetattr(STDIN_FILENO, &saved_) == 0) {
            termios raw = saved_;
            raw.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO | IEXTEN | ISIG));
            raw.c_iflag &= static_cast<tcflag_t>(~(IXON | ICRNL));
            raw.c_cc[VMIN] = 0;
            raw.c_cc[VTIME] = 0;
            configured_ = tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == 0;
        }
        return true;
    }

    void leave() {
        if (configured_) tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved_);
        configured_ = false;
    }

    /// The next input byte as a VT terminal sends it, or NoInput / EndOfInput.
    int readByte(int timeoutMs) {
        pollfd descriptor{.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
        const int result = ::poll(&descriptor, 1, timeoutMs);
        if (result <= 0 || (descriptor.revents & (POLLERR | POLLNVAL))) return NoInput;
        if (descriptor.revents & POLLIN) {
            unsigned char byte = 0;
            const ssize_t count = ::read(STDIN_FILENO, &byte, 1);
            return count == 1 ? byte : (count == 0 ? EndOfInput : NoInput);
        }
        return descriptor.revents & POLLHUP ? EndOfInput : NoInput;
    }

private:
    termios saved_{};
    bool configured_ = false;
};

}
