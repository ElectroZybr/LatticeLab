#pragma once

#include <algorithm>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <control/Wire.hpp>
#include <lattice-tools/Exception.hpp>

namespace Control::Platform {

/// A UDP socket in an IPv4 multicast group on every interface that is up: the route to the group
/// may lead into a VPN, the neighbours are on the LAN. Sends to the group, takes what the group sent
/// without waiting. Several processes of one machine share the port.
class MulticastSocket {
    SOCKET socket_ = INVALID_SOCKET;
    sockaddr_in group_{};
    std::vector<ULONG> joined_;

    static std::vector<in_addr> interfaces() {
        std::vector<in_addr> result;
        ULONG size = 16 * 1024;
        std::vector<unsigned char> buffer(size);
        auto* list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
        if (GetAdaptersAddresses(AF_INET, flags, nullptr, list, &size) == ERROR_BUFFER_OVERFLOW) {
            buffer.resize(size);
            list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        }
        if (GetAdaptersAddresses(AF_INET, flags, nullptr, list, &size) != NO_ERROR) return result;
        for (auto* adapter = list; adapter; adapter = adapter->Next) {
            if (adapter->OperStatus != IfOperStatusUp || (adapter->Flags & IP_ADAPTER_NO_MULTICAST)) continue;
            for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next)
                if (unicast->Address.lpSockaddr->sa_family == AF_INET)
                    result.push_back(reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr)->sin_addr);
        }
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
            if (::setsockopt(socket_, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&membership),
                             sizeof membership) == 0)
                joined_.push_back(address.s_addr);
        }
        return now;
    }

    void check(bool ok, const char* what) {
        if (ok) return;
        const auto code = WSAGetLastError();
        ::closesocket(socket_);
        WSACleanup();
        throw Lattice::Exception<MulticastSocket>("{}: WSA error {}", what, code);
    }

public:
    MulticastSocket(const std::string& group, uint16_t port) {
        WSADATA data;
        if (const auto code = WSAStartup(MAKEWORD(2, 2), &data))
            throw Lattice::Exception<MulticastSocket>("WSAStartup: error {}", code);
        socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        check(socket_ != INVALID_SOCKET, "socket");
        const BOOL one = TRUE;
        check(::setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one) == 0,
              "reuse address");
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_port = htons(port);
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        check(::bind(socket_, reinterpret_cast<sockaddr*>(&local), sizeof local) == 0, "bind");
        group_.sin_family = AF_INET;
        group_.sin_port = htons(port);
        check(::inet_pton(AF_INET, group.c_str(), &group_.sin_addr) == 1, "multicast group address");
        join();
        check(!joined_.empty(), "join group on any interface");
        const DWORD loop = 1, hops = 1;
        check(::setsockopt(socket_, IPPROTO_IP, IP_MULTICAST_LOOP, reinterpret_cast<const char*>(&loop), sizeof loop) ==
                  0,
              "multicast loop");
        check(::setsockopt(socket_, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&hops), sizeof hops) ==
                  0,
              "multicast hops");
        u_long nonBlocking = 1;
        check(::ioctlsocket(socket_, FIONBIO, &nonBlocking) == 0, "non-blocking");
    }
    ~MulticastSocket() {
        ::closesocket(socket_);
        WSACleanup();
    }
    MulticastSocket(const MulticastSocket&) = delete;
    MulticastSocket& operator=(const MulticastSocket&) = delete;

    /// To the group on every interface; false when none took it now: a beacon tries again later.
    bool send(std::span<const std::byte> data) {
        bool sent = false;
        for (const auto& address : join()) {
            if (::setsockopt(socket_, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&address),
                             sizeof address) != 0)
                continue;
            sent |= ::sendto(socket_, reinterpret_cast<const char*>(data.data()), int(data.size()), 0,
                             reinterpret_cast<const sockaddr*>(&group_), sizeof group_) == int(data.size());
        }
        return sent;
    }

    /// The next datagram and the IPv4 address it came from; none when nothing waits.
    std::optional<std::pair<Bytes, std::string>> receive() {
        Bytes data(1500);
        sockaddr_in from{};
        int size = sizeof from;
        const auto got = ::recvfrom(socket_, reinterpret_cast<char*>(data.data()), int(data.size()), 0,
                                    reinterpret_cast<sockaddr*>(&from), &size);
        if (got == SOCKET_ERROR) return std::nullopt;
        data.resize(size_t(got));
        char host[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &from.sin_addr, host, sizeof host);
        return std::pair{std::move(data), std::string{host}};
    }
};

}
