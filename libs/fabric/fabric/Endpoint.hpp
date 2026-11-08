#pragma once

#include <array>
#include <async/Result.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

/**
 @file Endpoint.hpp
 @brief Bulk data between nodes: tagged messages straight from and into the caller's host memory.

 A node listens on one port and connects to others. A connection is bound to a one-time token
 the two sides exchanged over a channel they already trust (Control); the port itself accepts
 nobody else. Data is not encrypted. Only the owner thread uses an Endpoint and its peers;
 `serve` moves the bytes and resolves the results, nothing here waits.
*/

namespace Fabric {

/// A one-time secret: the connecting side presents it, the listening side expects it.
struct Token {
    std::array<std::byte, 16> bytes{};

    static Token random();
    bool operator==(const Token&) const = default;
};

using Tag = uint64_t;

struct Limits {
    /// The largest message a peer may send; a larger one closes the connection.
    uint64_t message = uint64_t{1} << 32;
    /// Bytes of messages held for receives not yet posted; beyond it the connection is not read.
    uint64_t unexpected = uint64_t{256} << 20;
    /// Seconds an incoming connection has to present its token.
    uint32_t hello = 5;
};

class Endpoint;

/// One connection. Messages of one tag arrive in the order they were sent.
class Peer {
public:
    enum class Status { Connecting, Ready, Closed };

    Peer(Peer&&) noexcept;
    Peer& operator=(Peer&&) noexcept;
    /// Closes the connection.
    ~Peer();

    Status status() const;
    /// Why it closed; empty while open.
    const std::string& reason() const;

    /// `bytes` stay alive and unchanged until the result resolves; queued while connecting.
    Async::Result<void> send(Tag tag, std::span<const std::byte> bytes);
    /// The next message of `tag`, read into `into`; its size. A larger message fails the result.
    Async::Result<size_t> receive(Tag tag, std::span<std::byte> into);
    /// Pending results fail; results of an operation in flight — on the next `serve`.
    void close();

    struct Connection;

private:
    explicit Peer(std::shared_ptr<Connection> connection);
    std::shared_ptr<Connection> connection_;
    friend class Endpoint;
};

class Endpoint {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    /// Listens on `host`:`port` (`0` — any free one). Throws when it cannot.
    explicit Endpoint(const std::string& host = "127.0.0.1", uint16_t port = 0, Limits limits = {});
    /// Closes every connection; results of operations in flight fail.
    ~Endpoint();
    Endpoint(const Endpoint&) = delete;
    Endpoint& operator=(const Endpoint&) = delete;

    /// The port actually taken.
    uint16_t port() const;

    /// The incoming connection that presents `token`; connecting until it does.
    Peer expect(const Token& token);
    /// A connection to the endpoint at `host`:`port` that expects `token`.
    Peer connect(const std::string& host, uint16_t port, const Token& token);

    /// Runs the network work that is ready and resolves results; never waits.
    void serve();
};

}
