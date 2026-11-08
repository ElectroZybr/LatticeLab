#pragma once

#include <array>
#include <async/Result.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <lattice-tools/Exception.hpp>
#include <memory>
#include <span>
#include <string>
#include <vector>

/**
 @file Endpoint.hpp
 @brief Bulk data between nodes: tagged messages straight from and into the caller's host memory.

 A node listens on one address and connects to others. A connection is bound to a one-time
 token the two sides exchanged over a channel they already trust (Control); the address itself
 accepts nobody else. Data is not encrypted. Only the owner thread uses an Endpoint and its
 peers; `serve` moves the bytes and resolves the results.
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

/// Why a connection or an operation failed.
class LATTICE_EXCEPTION_VISIBLE Error : public Lattice::ExceptionBase {
public:
    enum class Code {
        Closed,      // the connection closed: by its owner, by the peer, on a network failure
        Refused,     // never connected: unreachable, or the token is not expected there
        TooLarge,    // a message over Limits::message
        DoesNotFit,  // a message larger than the receive's buffer
        Cancelled,   // a receive cancelled before its message began
        Unsupported, // a scheme or a kind of memory this build does not carry
        Address,     // an address that does not parse, or cannot be listened on
    };

    Error(Code code, std::string message) : ExceptionBase("Fabric", std::move(message)), code(code) {}
    Code code;
};

class Endpoint;

/// One connection. Messages of one tag arrive in the order they were sent; large messages of
/// different tags go in turns.
class Peer {
public:
    enum class Status { Connecting, Ready, Closed };

    struct Stats {
        uint64_t bytesSent = 0;
        uint64_t bytesReceived = 0;
        uint64_t messagesSent = 0;
        uint64_t messagesReceived = 0;
        /// Bytes of messages arrived before their receives.
        uint64_t held = 0;
    };

    Peer(Peer&&) noexcept;
    Peer& operator=(Peer&&) noexcept;
    /// Closes the connection.
    ~Peer();

    Status status() const;
    /// Why it closed; empty while open.
    const std::string& reason() const;
    Stats stats() const;

    /// `bytes` stay alive and unchanged until the result resolves; queued while connecting.
    Async::Result<void> send(Tag tag, std::span<const std::byte> bytes);
    /// The next message of `tag`, read into `into`; its size. A larger message fails the result.
    Async::Result<size_t> receive(Tag tag, std::span<std::byte> into);
    /// The next message of `tag` in a buffer of its own: for a size not known beforehand.
    Async::Result<std::vector<std::byte>> receive(Tag tag);
    /// Receives of `tag` whose messages have not begun fail with Cancelled.
    void cancel(Tag tag);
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
    /// Listens on `listen`: `tcp://host:port`, port 0 — any free one. Throws Error (Address,
    /// Unsupported) when it cannot.
    explicit Endpoint(const std::string& listen = "tcp://127.0.0.1:0", Limits limits = {});
    /// Closes every connection; results of operations in flight fail.
    ~Endpoint();
    Endpoint(const Endpoint&) = delete;
    Endpoint& operator=(const Endpoint&) = delete;

    /// Where it listens, the port actually taken: `tcp://0.0.0.0:7402`.
    std::string address() const;

    /// The incoming connection that presents `token`; connecting until it does.
    Peer expect(const Token& token);
    /// A connection to the endpoint at `address` that expects `token`.
    Peer connect(const std::string& address, const Token& token);

    /// Runs the network work that is ready and resolves results; never waits.
    void serve();
    /// As serve, first waiting up to `wait` for the network when nothing is ready.
    void serve(std::chrono::microseconds wait);
};

}
