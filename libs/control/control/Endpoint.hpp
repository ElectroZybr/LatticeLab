#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "Wire.hpp"

/**
 @file Endpoint.hpp
 @brief This node's end of the control network over ZeroMQ.

 The node listens for any node and connects to others; every connection carries messages both
 ways. Encrypted, peers prove themselves by CurveZMQ keys: an incoming peer is accepted only if
 its public key is allowed. Unencrypted, anyone who reaches the port connects, and the key a peer
 names is checked above (`allows`) without proof. Only the owner thread uses an Endpoint;
 nothing here waits.
*/

namespace Control {

/// A CurveZMQ key pair as Z85 text, 40 characters each.
struct Keys {
    std::string publicKey;
    std::string secretKey;

    static Keys generate();
};

using PeerId = uint64_t;

struct Message {
    PeerId peer;
    Bytes bytes;
};

class Endpoint {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    /// Listens on `listen` (`tcp://127.0.0.1:7400`; port `*` — any free one). Throws when it cannot.
    /// Both ends of a connection must agree on `encrypt`: otherwise it is never made.
    Endpoint(Keys keys, const std::string& listen, bool encrypt = true);
    ~Endpoint();
    Endpoint(const Endpoint&) = delete;
    Endpoint& operator=(const Endpoint&) = delete;

    /// The address it listens on, with the port actually taken.
    std::string address() const;
    const std::string& publicKey() const;
    bool encrypted() const noexcept;

    /// Incoming peers with this public key are accepted; all others are refused.
    void allow(const std::string& publicKey);
    /// No longer accepted from now on; a peer already connected stays.
    void forbid(const std::string& publicKey);
    bool allows(const std::string& publicKey) const;
    /// Incoming peers with keys not allowed connect too: their key is proven all the same, what
    /// they may do is the owner's to decide (keyOf, allows). Off: they are refused at once.
    void admitStrangers(bool admit);

    /// A connection to the node at `address` holding `serverKey`; ZeroMQ reconnects it on loss.
    PeerId connect(const std::string& address, const std::string& serverKey);
    void disconnect(PeerId peer);

    /// The peer's public key, Z85: proven when encrypted; of an unencrypted incoming peer — empty.
    std::optional<std::string> keyOf(PeerId peer) const;
    /// The IP an incoming peer connected from.
    std::optional<std::string> hostOf(PeerId peer) const;

    /// False when the peer is unknown or gone, or its queue is full.
    bool send(PeerId peer, std::span<const std::byte> bytes);

    /// The next message from any peer; also answers pending key checks.
    std::optional<Message> receive();
};

}
