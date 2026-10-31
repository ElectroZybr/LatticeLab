#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <control/Handshake.hpp>
#include <control/Wire.hpp>

namespace Control {

/// What a node says about itself to the local network: who it is and where it listens.
struct Announcement {
    std::string name;
    /// The TCP port of its endpoint; the host is where the datagram came from.
    uint16_t port = 0;
    std::string key;
    uint32_t protocol = Protocol;
    /// Tells a restarted node, and this process's own announcements, apart.
    uint64_t instance = 0;

    Bytes encode() const;
    /// None for a datagram of anything else, or of another layout.
    static std::optional<Announcement> decode(std::span<const std::byte> bytes);
};

/**
 @brief Announcements over UDP multicast in the local network: one group, one port for all nodes.

 Best effort: a datagram may be lost, the next announcement says the same. Routers do not pass
 it on (one hop). Several processes of one machine share the port and all hear every datagram,
 their own included.
*/
class Beacon {
public:
    static constexpr uint16_t DefaultPort = 7400;
    static constexpr std::string_view DefaultGroup = "239.255.74.1";

    struct Heard {
        Announcement announcement;
        /// IPv4 address the datagram came from.
        std::string host;
    };

    explicit Beacon(uint16_t port = DefaultPort, std::string_view group = DefaultGroup);
    ~Beacon();
    Beacon(const Beacon&) = delete;
    Beacon& operator=(const Beacon&) = delete;

    /// False when the network did not take it now.
    bool announce(const Announcement& announcement);
    /// Announcements that arrived since the last call; other datagrams are skipped. Never waits.
    std::vector<Heard> receive();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
