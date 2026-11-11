#pragma once

// Linux: a SOCK_SEQPACKET socket in the abstract namespace (no file), handles as SCM_RIGHTS. Messages keep their
// bounds, and a handle travels with the message it belongs to.
#include <cerrno>
#include <cstring>
#include <optional>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace Wgui::Platform {

class HandleSocket {
public:
    explicit HandleSocket(const std::string& name) {
        listener_ = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (listener_ < 0) return;
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        // A leading NUL: the abstract namespace, gone with the process.
        const std::string path = std::string(1, '\0') + name;
        std::memcpy(address.sun_path, path.data(), std::min(path.size(), sizeof(address.sun_path)));
        const auto length = socklen_t(offsetof(sockaddr_un, sun_path) + path.size());
        if (::bind(listener_, reinterpret_cast<sockaddr*>(&address), length) != 0 || ::listen(listener_, 1) != 0) {
            ::close(listener_);
            listener_ = -1;
            return;
        }
        address_ = "@" + name;
    }
    ~HandleSocket() {
        if (peer_ >= 0) ::close(peer_);
        if (listener_ >= 0) ::close(listener_);
    }

    const std::string& address() const { return address_; }
    bool connected() const { return peer_ >= 0; }

    // A peer waiting to connect replaces the old one; true when one was accepted.
    bool accept() {
        if (listener_ < 0) return false;
        const int peer = ::accept4(listener_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (peer < 0) return false;
        drop();
        peer_ = peer;
        return true;
    }

    void drop() {
        if (peer_ >= 0) ::close(peer_);
        peer_ = -1;
    }

    // One message, if any; nullopt also when the peer is gone (then it is dropped).
    std::optional<std::string> receive() {
        if (peer_ < 0) return std::nullopt;
        char buffer[256];
        const auto read = ::recv(peer_, buffer, sizeof(buffer), 0);
        if (read > 0) return std::string(buffer, size_t(read));
        if (read == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) drop();
        return std::nullopt;
    }

    // One message with an optional handle (-1: none); the kernel gives the peer its own copy of the handle.
    bool send(const void* data, size_t size, int handle) {
        if (peer_ < 0) return false;
        iovec part{const_cast<void*>(data), size};
        msghdr message{};
        message.msg_iov = &part;
        message.msg_iovlen = 1;
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
        if (handle >= 0) {
            message.msg_control = control;
            message.msg_controllen = sizeof(control);
            cmsghdr* header = CMSG_FIRSTHDR(&message);
            header->cmsg_level = SOL_SOCKET;
            header->cmsg_type = SCM_RIGHTS;
            header->cmsg_len = CMSG_LEN(sizeof(int));
            std::memcpy(CMSG_DATA(header), &handle, sizeof(int));
        }
        if (::sendmsg(peer_, &message, MSG_NOSIGNAL) == ssize_t(size)) return true;
        if (errno != EAGAIN && errno != EWOULDBLOCK) drop();
        return false;
    }

private:
    int listener_ = -1;
    int peer_ = -1;
    std::string address_;
};

}
