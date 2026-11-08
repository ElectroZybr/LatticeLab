#include <charconv>
#include <random>

#include "Backend.hpp"

namespace Fabric {

namespace Detail {

void put(std::byte* out, uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out[i] = std::byte(value >> (8 * i));
}

uint64_t take(const std::byte* in, int bytes) {
    uint64_t value = 0;
    for (int i = 0; i < bytes; ++i) value |= uint64_t(in[i]) << (8 * i);
    return value;
}

Address parse(std::string_view address, std::string_view scheme) {
    const auto notAddress = [&] {
        return Error(Code::Address, std::format("'{}' is not an address: {}://host:port", address, scheme));
    };
    const auto separator = address.find("://");
    if (separator == std::string_view::npos) throw notAddress();
    if (address.substr(0, separator) != scheme)
        throw Error(Code::Unsupported, std::format("'{}': not a {}:// address", address, scheme));
    const auto rest = address.substr(separator + 3);
    const auto colon = rest.rfind(':');
    if (colon == std::string_view::npos) throw notAddress();
    auto host = rest.substr(0, colon);
    if (host.size() > 1 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
    const auto port = rest.substr(colon + 1);
    Address result{std::string{host}};
    const auto [end, failure] = std::from_chars(port.data(), port.data() + port.size(), result.port);
    if (host.empty() || port.empty() || failure != std::errc{} || end != port.data() + port.size()) throw notAddress();
    return result;
}

std::string addressOf(std::string_view scheme, std::string_view host, uint16_t port) {
    return host.find(':') == std::string_view::npos ? std::format("{}://{}:{}", scheme, host, port)
                                                    : std::format("{}://[{}]:{}", scheme, host, port);
}

}

namespace {

std::unique_ptr<Backend> backendFor(const std::string& listen, const Limits& limits) {
    if (listen.starts_with("tcp://")) return tcpBackend(listen, limits);
    if (listen.starts_with("ucx://")) return ucxBackend(listen, limits);
    if (listen.find("://") != std::string::npos)
        throw Error(Error::Code::Unsupported, std::format("'{}': tcp:// and ucx:// are carried", listen));
    throw Error(Error::Code::Address, std::format("'{}' is not an address: tcp://host:port", listen));
}

}

Token Token::random() {
    std::random_device device;
    Token token;
    for (size_t i = 0; i < token.bytes.size(); i += 4) Detail::put(token.bytes.data() + i, device(), 4);
    return token;
}

Peer::Peer(std::shared_ptr<Connection> connection) : connection_(std::move(connection)) {}
Peer::Peer(Peer&&) noexcept = default;
Peer& Peer::operator=(Peer&& other) noexcept {
    if (this != &other) {
        close();
        connection_ = std::move(other.connection_);
    }
    return *this;
}
Peer::~Peer() { close(); }

Peer::Status Peer::status() const { return connection_->status; }
const std::string& Peer::reason() const { return connection_->reason; }
Peer::Stats Peer::stats() const {
    auto stats = connection_->stats;
    stats.held = connection_->held();
    return stats;
}
Async::Result<void> Peer::send(Tag tag, std::span<const std::byte> bytes) { return connection_->send(tag, bytes); }
Async::Result<size_t> Peer::receive(Tag tag, std::span<std::byte> into) { return connection_->receive(tag, into); }
Async::Result<std::vector<std::byte>> Peer::receive(Tag tag) { return connection_->receive(tag); }
void Peer::cancel(Tag tag) { connection_->cancel(tag); }
void Peer::close() {
    if (connection_) connection_->shut("closed by its owner");
}

struct Endpoint::Impl { std::unique_ptr<Backend> backend; };

Endpoint::Endpoint(const std::string& listen, Limits limits)
    : impl_(std::make_unique<Impl>(backendFor(listen, limits))) {}
Endpoint::~Endpoint() = default;

std::string Endpoint::address() const { return impl_->backend->address(); }
Peer Endpoint::expect(const Token& token) { return Peer{impl_->backend->expect(token)}; }
Peer Endpoint::connect(const std::string& address, const Token& token) {
    return Peer{impl_->backend->connect(address, token)};
}
void Endpoint::serve() { impl_->backend->serve(); }
void Endpoint::serve(std::chrono::microseconds wait) { impl_->backend->serve(wait); }

}
