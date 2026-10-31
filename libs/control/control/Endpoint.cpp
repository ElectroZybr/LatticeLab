#include "Endpoint.hpp"

#include <array>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <zmq.hpp>
#include <zmq_addon.hpp>

namespace Control {

namespace {

using Error = Lattice::Exception<Endpoint>;
constexpr int64_t MaxMessage = 16 << 20;
constexpr size_t KeySize = 32;

std::string binaryKey(const std::string& z85) {
    std::array<uint8_t, KeySize> key;
    if (z85.size() != 40 || !zmq_z85_decode(key.data(), z85.c_str())) throw Error("'{}' is not a Z85 key", z85);
    return {reinterpret_cast<const char*>(key.data()), key.size()};
}

std::string z85Key(std::span<const std::byte> key) {
    std::array<char, 41> text{};
    zmq_z85_encode(text.data(), reinterpret_cast<const uint8_t*>(key.data()), key.size());
    return text.data();
}

Bytes bytesOf(const zmq::message_t& message) {
    const auto* data = static_cast<const std::byte*>(message.data());
    return {data, data + message.size()};
}

void configure(zmq::socket_t& socket) {
    // Closing keeps a moment for what is queued (a goodbye), never longer.
    socket.set(zmq::sockopt::linger, 200);
    // A peer that sends more is disconnected: a corrupt or hostile stream.
    socket.set(zmq::sockopt::maxmsgsize, MaxMessage);
}

}

Keys Keys::generate() {
    std::array<char, 41> publicKey{}, secretKey{};
    if (zmq_curve_keypair(publicKey.data(), secretKey.data()) != 0) throw Error("CurveZMQ is not available");
    return {publicKey.data(), secretKey.data()};
}

struct Endpoint::Impl {
    Keys keys;
    bool encrypt = true;
    zmq::context_t context;
    // Key checks of incoming connections (ZAP): answered in receive, on the owner thread.
    zmq::socket_t zap{context, zmq::socket_type::rep};
    zmq::socket_t router{context, zmq::socket_type::router};
    std::unordered_set<std::string> allowed;
    bool strangers = false;

    struct Outgoing {
        zmq::socket_t socket;
        std::string key;
    };
    std::unordered_map<PeerId, Outgoing> outgoing;
    struct Incoming {
        std::string route;
        std::string key;
        std::string host;
    };
    std::unordered_map<PeerId, Incoming> incoming;
    std::unordered_map<std::string, PeerId> routes;
    PeerId next = 1;

    void answerKeyChecks() {
        std::vector<zmq::message_t> request;
        while (zmq::recv_multipart(zap, std::back_inserter(request), zmq::recv_flags::dontwait)) {
            // version, request id, domain, address, identity, mechanism, client key
            const bool curve = request.size() >= 7 && request[5].to_string_view() == "CURVE";
            const bool accepted = curve && (strangers || allowed.contains(request[6].to_string()));
            const std::string user =
                curve ? z85Key(std::as_bytes(std::span{request[6].data<char>(), request[6].size()})) : std::string{};
            std::array<zmq::const_buffer, 6> reply{zmq::str_buffer("1.0"),
                                                   zmq::buffer(request.size() > 1 ? request[1].data() : nullptr,
                                                               request.size() > 1 ? request[1].size() : 0),
                                                   accepted ? zmq::str_buffer("200") : zmq::str_buffer("400"),
                                                   accepted ? zmq::str_buffer("OK")
                                                            : zmq::str_buffer("key not allowed"),
                                                   zmq::buffer(user),
                                                   zmq::str_buffer("")};
            zmq::send_multipart(zap, reply);
            request.clear();
        }
    }

    void secure(zmq::socket_t& socket, const std::string& serverKey) {
        if (!encrypt) return;
        socket.set(zmq::sockopt::curve_serverkey, serverKey);
        socket.set(zmq::sockopt::curve_publickey, keys.publicKey);
        socket.set(zmq::sockopt::curve_secretkey, keys.secretKey);
    }

    std::optional<Message> fromRouter() {
        std::vector<zmq::message_t> parts;
        if (!zmq::recv_multipart(router, std::back_inserter(parts), zmq::recv_flags::dontwait)) return std::nullopt;
        if (parts.size() != 2) return std::nullopt;
        auto [route, added] = routes.try_emplace(parts[0].to_string(), next);
        if (added)
            // Without CurveZMQ there is no proven key to read.
            incoming.emplace(next++, Incoming{route->first, encrypt ? parts[1].gets("User-Id") : std::string{},
                                              parts[1].gets("Peer-Address")});
        return Message{route->second, bytesOf(parts[1])};
    }
};

Endpoint::Endpoint(Keys keys, const std::string& listen, bool encrypt) : impl_(std::make_unique<Impl>()) {
    impl_->keys = std::move(keys);
    impl_->encrypt = encrypt;
    auto& router = impl_->router;
    configure(router);
    if (encrypt) {
        if (!zmq_has("curve")) throw Error("libzmq is built without CurveZMQ");
        // The key check handler of this context must exist before the server socket.
        impl_->zap.bind("inproc://zeromq.zap.01");
        router.set(zmq::sockopt::curve_server, true);
        router.set(zmq::sockopt::curve_secretkey, impl_->keys.secretKey);
    }
    // Sending to a gone peer fails instead of dropping the message silently.
    router.set(zmq::sockopt::router_mandatory, true);
    try {
        router.bind(listen);
    } catch (const zmq::error_t& error) { throw Error("cannot listen on {}: {}", listen, error.what()); }
}

Endpoint::~Endpoint() = default;

std::string Endpoint::address() const { return impl_->router.get(zmq::sockopt::last_endpoint); }

const std::string& Endpoint::publicKey() const { return impl_->keys.publicKey; }

bool Endpoint::encrypted() const noexcept { return impl_->encrypt; }

void Endpoint::allow(const std::string& publicKey) { impl_->allowed.insert(binaryKey(publicKey)); }

void Endpoint::forbid(const std::string& publicKey) { impl_->allowed.erase(binaryKey(publicKey)); }

void Endpoint::admitStrangers(bool admit) { impl_->strangers = admit; }

bool Endpoint::allows(const std::string& publicKey) const {
    try {
        return impl_->allowed.contains(binaryKey(publicKey));
    } catch (const Lattice::ExceptionBase&) { return false; }
}

PeerId Endpoint::connect(const std::string& address, const std::string& serverKey) {
    binaryKey(serverKey);
    zmq::socket_t socket{impl_->context, zmq::socket_type::dealer};
    configure(socket);
    impl_->secure(socket, serverKey);
    try {
        socket.connect(address);
    } catch (const zmq::error_t& error) { throw Error("cannot connect to {}: {}", address, error.what()); }
    const PeerId peer = impl_->next++;
    impl_->outgoing.emplace(peer, Impl::Outgoing{std::move(socket), serverKey});
    return peer;
}

void Endpoint::disconnect(PeerId peer) {
    impl_->outgoing.erase(peer);
    if (auto found = impl_->incoming.find(peer); found != impl_->incoming.end()) {
        impl_->routes.erase(found->second.route);
        impl_->incoming.erase(found);
    }
}

std::optional<std::string> Endpoint::keyOf(PeerId peer) const {
    if (auto found = impl_->outgoing.find(peer); found != impl_->outgoing.end()) return found->second.key;
    if (auto found = impl_->incoming.find(peer); found != impl_->incoming.end()) return found->second.key;
    return std::nullopt;
}

std::optional<std::string> Endpoint::hostOf(PeerId peer) const {
    if (auto found = impl_->incoming.find(peer); found != impl_->incoming.end()) return found->second.host;
    return std::nullopt;
}

bool Endpoint::send(PeerId peer, std::span<const std::byte> bytes) {
    const auto payload = zmq::buffer(bytes.data(), bytes.size());
    try {
        if (auto found = impl_->outgoing.find(peer); found != impl_->outgoing.end())
            return found->second.socket.send(payload, zmq::send_flags::dontwait).has_value();
        auto found = impl_->incoming.find(peer);
        if (found == impl_->incoming.end()) return false;
        auto& router = impl_->router;
        if (!router.send(zmq::buffer(found->second.route), zmq::send_flags::dontwait | zmq::send_flags::sndmore))
            return false;
        return router.send(payload, zmq::send_flags::dontwait).has_value();
    } catch (const zmq::error_t&) {
        // The route is gone: the peer disconnected.
        return false;
    }
}

std::optional<Message> Endpoint::receive() {
    impl_->answerKeyChecks();
    if (auto message = impl_->fromRouter()) return message;
    for (auto& [peer, outgoing] : impl_->outgoing) {
        zmq::message_t message;
        if (outgoing.socket.recv(message, zmq::recv_flags::dontwait)) return Message{peer, bytesOf(message)};
    }
    return std::nullopt;
}

}
