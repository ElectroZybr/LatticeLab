#pragma once

#include <cerrno>
#include <cstring>
#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <control/Wire.hpp>
#include <lattice-tools/Exception.hpp>

namespace Control::Platform {

/// A UDP socket in an IPv4 multicast group on every interface that is up: the route to the group
/// may lead into a VPN, the neighbours are on the LAN. Sends to the group, takes what the group sent
/// without waiting. Several processes of one machine share the port.
class MulticastSocket {
    int fd_ = -1;
    sockaddr_in group_{};
    std::vector<in_addr_t> joined_;

    static std::vector<in_addr> interfaces() {
        std::vector<in_addr> result;
        ifaddrs* list = nullptr;
        if (::getifaddrs(&list) != 0) return result;
        for (auto* item = list; item; item = item->ifa_next)
            if (item->ifa_addr && item->ifa_addr->sa_family == AF_INET && (item->ifa_flags & IFF_UP) &&
                (item->ifa_flags & IFF_MULTICAST))
                result.push_back(reinterpret_cast<const sockaddr_in*>(item->ifa_addr)->sin_addr);
        ::freeifaddrs(list);
        return result;
    }

    // Interfaces come and go (Wi-Fi, VPN): the new ones join, a failure only skips that one.
    std::vector<in_addr> join() {
        auto now = interfaces();
        for (const auto& address : now) {
            if (std::ranges::contains(joined_, address.s_addr)) continue;
            ip_mreq membership{};
            membership.imr_multiaddr = group_.sin_addr;
            membership.imr_interface = address;
            if (::setsockopt(fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof membership) == 0)
                joined_.push_back(address.s_addr);
        }
        return now;
    }

    void check(bool ok, const char* what) {
        if (ok) return;
        const auto reason = std::strerror(errno);
        ::close(fd_);
        throw Lattice::Exception<MulticastSocket>("{}: {}", what, reason);
    }

public:
    MulticastSocket(const std::string& group, uint16_t port) {
        fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) throw Lattice::Exception<MulticastSocket>("socket: {}", std::strerror(errno));
        const int one = 1;
        check(::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) == 0, "reuse address");
#ifdef SO_REUSEPORT
        check(::setsockopt(fd_, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one) == 0, "reuse port");
#endif
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_port = htons(port);
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        check(::bind(fd_, reinterpret_cast<sockaddr*>(&local), sizeof local) == 0, "bind");
        group_.sin_family = AF_INET;
        group_.sin_port = htons(port);
        check(::inet_pton(AF_INET, group.c_str(), &group_.sin_addr) == 1, "multicast group address");
        join();
        check(!joined_.empty(), "join group on any interface");
        const unsigned char loop = 1, hops = 1;
        check(::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop) == 0, "multicast loop");
        check(::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_TTL, &hops, sizeof hops) == 0, "multicast hops");
        check(::fcntl(fd_, F_SETFL, ::fcntl(fd_, F_GETFL) | O_NONBLOCK) == 0, "non-blocking");
    }
    ~MulticastSocket() { ::close(fd_); }
    MulticastSocket(const MulticastSocket&) = delete;
    MulticastSocket& operator=(const MulticastSocket&) = delete;

    /// To the group on every interface; false when none took it now: a beacon tries again later.
    bool send(std::span<const std::byte> data) {
        bool sent = false;
        for (const auto& address : join()) {
            if (::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_IF, &address, sizeof address) != 0) continue;
            sent |= ::sendto(fd_, data.data(), data.size(), 0, reinterpret_cast<const sockaddr*>(&group_),
                             sizeof group_) == ssize_t(data.size());
        }
        return sent;
    }

    /// The next datagram and the IPv4 address it came from; none when nothing waits.
    std::optional<std::pair<Bytes, std::string>> receive() {
        Bytes data(1500);
        sockaddr_in from{};
        socklen_t size = sizeof from;
        const auto got = ::recvfrom(fd_, data.data(), data.size(), 0, reinterpret_cast<sockaddr*>(&from), &size);
        if (got < 0) return std::nullopt;
        data.resize(size_t(got));
        char host[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &from.sin_addr, host, sizeof host);
        return std::pair{std::move(data), std::string{host}};
    }
};

}
