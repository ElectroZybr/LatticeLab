#pragma once

#include <cstring>
#include <format>
#include <memory>
#include <string_view>

#include "Endpoint.hpp"

// Inside Fabric: what every backend implements and shares. Not a header of the library's users.

namespace Fabric {

/// One connection of a backend; results of an operation in flight fail only once it lets the buffer go.
struct Peer::Connection {
    Status status = Status::Connecting;
    std::string reason;
    Stats stats;

    virtual ~Connection() = default;
    /// Bytes of messages arrived before their receives.
    virtual uint64_t held() const = 0;
    virtual Async::Result<void> send(Tag tag, std::span<const std::byte> bytes) = 0;
    virtual Async::Result<size_t> receive(Tag tag, std::span<std::byte> into) = 0;
    virtual Async::Result<std::vector<std::byte>> receive(Tag tag) = 0;
    virtual void cancel(Tag tag) = 0;
    virtual void shut(const std::string& why) = 0;
};

/// What an Endpoint is for one scheme.
struct Backend {
    virtual ~Backend() = default;
    virtual std::string address() const = 0;
    virtual std::shared_ptr<Peer::Connection> expect(const Token& token) = 0;
    virtual std::shared_ptr<Peer::Connection> connect(const std::string& address, const Token& token) = 0;
    virtual void serve() = 0;
    virtual void serve(std::chrono::microseconds wait) = 0;
};

std::unique_ptr<Backend> tcpBackend(const std::string& listen, const Limits& limits);
/// Throws Unsupported in a build without UCX.
std::unique_ptr<Backend> ucxBackend(const std::string& listen, const Limits& limits);

namespace Detail {

using Code = Error::Code;

inline std::exception_ptr error(Code code, std::string message) {
    return std::make_exception_ptr(Error(code, std::move(message)));
}

template<class T>
Async::Result<T> failed(Code code, std::string message) {
    Async::ResultSource<T> source;
    source.fail(error(code, std::move(message)));
    return source.result();
}

inline std::string doesNotFit(uint64_t size, size_t room) {
    return std::format("a message of {} bytes does not fit {} bytes", size, room);
}
inline std::string overLimit(uint64_t size, uint64_t limit) {
    return std::format("a message of {} bytes is over the limit of {}", size, limit);
}

template<class T>
using Source = std::unique_ptr<Async::ResultSource<T>>;

/// A receive waiting for its message: into the caller's buffer, or `owned` — into its own.
struct Posted {
    std::span<std::byte> into;
    Source<size_t> done;
    Source<std::vector<std::byte>> owned;

    void fail(const std::exception_ptr& failure) {
        if (done) done->fail(failure);
        if (owned) owned->fail(failure);
    }
    /// A whole message in memory: copied into the caller's buffer or moved into the result.
    void deliver(std::vector<std::byte> bytes) {
        if (owned) return void(owned->set(std::move(bytes)));
        if (bytes.size() > into.size())
            return void(done->fail(error(Code::DoesNotFit, doesNotFit(bytes.size(), into.size()))));
        std::memcpy(into.data(), bytes.data(), bytes.size());
        done->set(bytes.size());
    }
};

inline Posted posted(std::span<std::byte> into) {
    return {into, std::make_unique<Async::ResultSource<size_t>>(), nullptr};
}
inline Posted posted() { return {{}, nullptr, std::make_unique<Async::ResultSource<std::vector<std::byte>>>()}; }

struct Address {
    std::string host;
    uint16_t port = 0;
};

/// `<scheme>://host:port`, IPv6 host in brackets.
Address parse(std::string_view address, std::string_view scheme);
std::string addressOf(std::string_view scheme, std::string_view host, uint16_t port);

void put(std::byte* out, uint64_t value, int bytes);
uint64_t take(const std::byte* in, int bytes);

}

}
