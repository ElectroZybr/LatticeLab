#pragma once

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace Console::Platform {

inline std::string socketDirectory() {
    if (const char* runtime = std::getenv("XDG_RUNTIME_DIR");
        runtime && *runtime && std::filesystem::is_directory(runtime))
        return runtime;
    return "/tmp";
}

inline std::string defaultSocketAddress() {
    return (std::filesystem::path(socketDirectory()) / ("latticelab-cli-" + std::to_string(::getpid()) + ".sock"))
        .string();
}

inline bool configureNonBlockingSocket(int fd) noexcept {
    if (fd < 0) return false;
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) return false;
    if (::fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) return false;
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    return true;
}

inline void setEnv(const char* name, const std::string& value) { ::setenv(name, value.c_str(), 1); }

inline void unsetEnvIf(const char* name, const std::string& expected) {
    if (const char* current = std::getenv(name); current && expected == current) ::unsetenv(name);
}

inline std::pair<uint16_t, uint16_t> terminalSize() {
    winsize ws{};
    if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) return {ws.ws_col, ws.ws_row};
    if (::ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) return {ws.ws_col, ws.ws_row};
    return {80, 24};
}

class AttachConnection final {
public:
    explicit AttachConnection(int fd) : fd_(fd) {
#ifdef SO_NOSIGPIPE
        int one = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    }
    ~AttachConnection() { close(); }

    AttachConnection(const AttachConnection&) = delete;
    AttachConnection& operator=(const AttachConnection&) = delete;

    bool valid() const noexcept { return fd_ >= 0 && !closed_; }
    bool closed() const noexcept { return closed_ || fd_ < 0; }
    int fd() const noexcept { return fd_; }

    /// Non-blocking read: >0 bytes read, 0 would block, -1 EOF/error.
    int read(void* dst, size_t maxBytes) {
        if (closed_ || fd_ < 0) return -1;
        while (true) {
            const ssize_t n = ::read(fd_, dst, maxBytes);
            if (n > 0) return static_cast<int>(n);
            if (n == 0) {
                closed_ = true;
                return -1;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            closed_ = true;
            return -1;
        }
    }

    bool waitReadable(int timeoutMs) {
        if (closed_ || fd_ < 0) return false;
        pollfd pfd{.fd = fd_, .events = POLLIN, .revents = 0};
        const int rc = ::poll(&pfd, 1, timeoutMs);
        return rc > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0;
    }

    bool writeAll(std::string_view data) {
        if (closed_ || fd_ < 0) return false;
        writeBuf_.append(data);
        return flush();
    }

    bool flush() {
        if (closed_ || fd_ < 0) return false;
        size_t offset = 0;
        while (offset < writeBuf_.size()) {
#ifdef MSG_NOSIGNAL
            const ssize_t n = ::send(fd_, writeBuf_.data() + offset, writeBuf_.size() - offset, MSG_NOSIGNAL);
#else
            const ssize_t n = ::send(fd_, writeBuf_.data() + offset, writeBuf_.size() - offset, 0);
#endif
            if (n > 0) {
                offset += static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            closed_ = true;
            writeBuf_.clear();
            return false;
        }
        if (offset > 0) writeBuf_.erase(0, offset);
        return true;
    }

    void close() {
        writeBuf_.clear();
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        closed_ = true;
    }

    /// Wait for either stdin (bit 1) or socket (bit 2) readability.
    int waitInputOrSocket(int timeoutMs) const {
        if (fd_ < 0 || closed_) return 2;
        pollfd pfds[2]{
            {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0},
            {.fd = fd_, .events = POLLIN, .revents = 0},
        };
        const int rc = ::poll(pfds, 2, timeoutMs);
        if (rc < 0) return errno == EINTR ? 0 : -1;
        if (rc == 0) return 0;
        int mask = 0;
        if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) mask |= 1;
        if (pfds[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) mask |= 2;
        return mask;
    }

private:
    int fd_ = -1;
    bool closed_ = false;
    std::string writeBuf_;
};

class AttachListener final {
public:
    explicit AttachListener(std::string address) : address_(std::move(address)) {
        if (address_.empty()) address_ = defaultSocketAddress();
        sockaddr_un un{};
        if (address_.size() >= sizeof(un.sun_path)) return;
        ::unlink(address_.c_str());
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (!configureNonBlockingSocket(fd)) {
            if (fd >= 0) ::close(fd);
            return;
        }
        un.sun_family = AF_UNIX;
        std::memcpy(un.sun_path, address_.data(), address_.size());
        const socklen_t len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + address_.size() + 1);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&un), len) != 0 || ::listen(fd, 16) != 0) {
            ::close(fd);
            ::unlink(address_.c_str());
            return;
        }
        ::chmod(address_.c_str(), 0600);
        fd_ = fd;
    }

    ~AttachListener() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
            ::unlink(address_.c_str());
        }
    }

    AttachListener(const AttachListener&) = delete;
    AttachListener& operator=(const AttachListener&) = delete;

    bool listening() const noexcept { return fd_ >= 0; }
    const std::string& address() const noexcept { return address_; }

    std::unique_ptr<AttachConnection> accept() {
        if (fd_ < 0) return nullptr;
        const int client = ::accept(fd_, nullptr, nullptr);
        if (!configureNonBlockingSocket(client)) {
            if (client >= 0) ::close(client);
            return nullptr;
        }
        return std::make_unique<AttachConnection>(client);
    }

private:
    std::string address_;
    int fd_ = -1;
};

inline std::unique_ptr<AttachConnection> connectAttach(const std::string& address) {
    sockaddr_un un{};
    if (address.empty() || address.size() >= sizeof(un.sun_path)) return nullptr;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (!configureNonBlockingSocket(fd)) {
        if (fd >= 0) ::close(fd);
        return nullptr;
    }
    un.sun_family = AF_UNIX;
    std::memcpy(un.sun_path, address.data(), address.size());
    const socklen_t len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + address.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&un), len) != 0) {
        if (errno != EINPROGRESS) {
            ::close(fd);
            return nullptr;
        }
        pollfd pfd{.fd = fd, .events = POLLOUT, .revents = 0};
        if (::poll(&pfd, 1, 500) <= 0) {
            ::close(fd);
            return nullptr;
        }
        int err = 0;
        socklen_t errLen = sizeof(err);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &errLen) != 0 || err != 0) {
            ::close(fd);
            return nullptr;
        }
    }
    return std::make_unique<AttachConnection>(fd);
}

inline std::vector<std::string> discoverSockets() {
    std::vector<std::string> found;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(socketDirectory(), ec)) {
        if (ec) break;
        const auto name = entry.path().filename().string();
        if (!name.starts_with("latticelab-cli-") || !name.ends_with(".sock")) continue;
        const std::string path = entry.path().string();
        if (auto probe = connectAttach(path)) found.push_back(path);
    }
    std::sort(found.begin(), found.end());
    return found;
}

}
