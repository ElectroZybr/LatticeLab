#pragma once

#include <algorithm>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

#include "Wire.hpp"

namespace Control {

/// Bumped on any change of a message layout: peers with another version refuse each other.
constexpr uint32_t Protocol = 4;

struct PackageVersion {
    std::string id;
    uint32_t major = 0, minor = 0, patch = 0;
};

/// The first message of a connection, both ways: who the node is and what it runs.
struct Handshake {
    static constexpr uint16_t Type = 1;

    uint32_t protocol = Protocol;
    /// New at every start of the process: a restarted node is another one.
    uint64_t instance = 0;
    std::string name;
    /// Its public key: proven by the connection when encrypted, only named when not.
    std::string key;
    /// Where the node listens, as it bound it: a wildcard host is the peer's to fill in.
    std::string address;
    std::vector<PackageVersion> packages;

    Bytes encode() const {
        return message(Type, [&](Writer& writer) {
            writer.u32(protocol);
            writer.u64(instance);
            writer.string(name);
            writer.string(key);
            writer.string(address);
            writer.u32(static_cast<uint32_t>(packages.size()));
            for (const auto& package : packages) {
                writer.string(package.id);
                writer.u32(package.major);
                writer.u32(package.minor);
                writer.u32(package.patch);
            }
        });
    }

    /// `reader` is past the type.
    static Handshake decode(Reader& reader) {
        Handshake handshake;
        handshake.protocol = reader.u32();
        // The rest of another protocol may have another layout.
        if (handshake.protocol != Protocol) return handshake;
        handshake.instance = reader.u64();
        handshake.name = reader.string();
        handshake.key = reader.string();
        handshake.address = reader.string();
        handshake.packages.resize(reader.count(16));
        for (auto& package : handshake.packages) {
            package.id = reader.string();
            package.major = reader.u32();
            package.minor = reader.u32();
            package.patch = reader.u32();
        }
        reader.finish();
        return handshake;
    }

    /// Why this node cannot work with `peer`: another protocol, a common package of another
    /// major version. Empty — compatible.
    std::vector<std::string> conflicts(const Handshake& peer) const {
        if (peer.protocol != protocol) return {std::format("protocol {} here, {} there", protocol, peer.protocol)};
        std::vector<std::string> result;
        for (const auto& mine : packages) {
            auto theirs = std::ranges::find(peer.packages, mine.id, &PackageVersion::id);
            if (theirs != peer.packages.end() && theirs->major != mine.major)
                result.push_back(std::format("{} {}.{}.{} here, {}.{}.{} there", mine.id, mine.major, mine.minor,
                                             mine.patch, theirs->major, theirs->minor, theirs->patch));
        }
        return result;
    }
};

}
