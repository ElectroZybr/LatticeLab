#include "Network.hpp"
#include "PullSink.hpp"

#include <cstring>
#include <format>
#include <random>

#include <lattice-tools/Exception.hpp>

namespace Nodes {

namespace {

using Clock = std::chrono::steady_clock;

// Messages after the channel's own types; Exec is a request.
enum Type : uint16_t {
    Refuse = 16,
    Ping = 17,
    Pong = 18,
    Note = 19,
    Bye = 20,
    Wait = 21,
    Session = 22,
    Summary = 23,
    PieceType = 24,
    PullStop = 25
};
enum Kind : uint16_t { Exec = 1, Data = 2, DataEcho = 3, DataPull = 4 };
constexpr uint64_t MaxEcho = uint64_t{1} << 30;
constexpr std::chrono::seconds DataTimeout{5};
constexpr std::chrono::milliseconds MeasureServe{50};

// `tcp://host:port` → host and port; `*` stays, brackets of IPv6 go.
std::pair<std::string, std::string> hostAndPort(std::string_view address) {
    if (address.starts_with("tcp://")) address.remove_prefix(6);
    const auto colon = address.rfind(':');
    auto host = address.substr(0, colon);
    if (host.size() > 1 && host.front() == '[') host = host.substr(1, host.size() - 2);
    return {std::string{host == "*" ? "0.0.0.0" : host}, std::string{address.substr(colon + 1)}};
}

std::string tcp(std::string_view host, std::string_view port) {
    return host.find(':') == std::string_view::npos ? std::format("tcp://{}:{}", host, port)
                                                    : std::format("tcp://[{}]:{}", host, port);
}

uint64_t ticks(Clock::time_point time) {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
}

template<class Error>
std::exception_ptr error(std::string text) {
    return std::make_exception_ptr(Error(std::move(text)));
}

template<class T>
Async::Result<T> failed(std::string text) {
    Async::ResultSource<T> source;
    source.fail(error<std::runtime_error>(std::move(text)));
    return source.result();
}

}

Network::Network(Network&&) = default;
Network::~Network() = default;

Network::Network(std::string name, std::vector<Control::PackageVersion> packages, Run run, KeysSource keys)
    : name(std::move(name)), keysSource_(std::move(keys)), run_(std::move(run)) {
    self_.instance = std::random_device{}() | (uint64_t(std::random_device{}()) << 32);
    self_.packages = std::move(packages);
}

void Network::start() { endpoint(); }

Control::Endpoint& Network::endpoint() {
    if (!endpoint_) {
        keys_ = keysSource_();
        std::unique_ptr<Control::Endpoint> endpoint;
        try {
            endpoint = std::make_unique<Control::Endpoint>(keys_, listen, encrypt);
        } catch (const std::exception& failure) {
            // The endpoint names the address and why; where to change it is ours to say.
            throw Lattice::Exception<Network>("{} (listen in user/nodes/self.toml)", failure.what());
        }
        const auto address = endpoint->address();
        const auto port = uint16_t(std::stoul(hostAndPort(address).second));
        if (dataPort < 0 || dataPort > 65535)
            throw Lattice::Exception<Network>("data port {} is not a port (data in user/nodes/self.toml)", dataPort);
        const auto data = dataPort ? uint16_t(dataPort) : listen.ends_with(":*") ? uint16_t(0) : uint16_t(port + 1);
        try {
            fabric_ = std::make_unique<Fabric::Endpoint>(tcp(hostAndPort(address).first, std::to_string(data)));
        } catch (const std::exception& failure) {
            throw Lattice::Exception<Network>("{} (data in user/nodes/self.toml)", failure.what());
        }
        endpoint_ = std::move(endpoint);
        endpoint_->admitStrangers(ask);
        channel_ = std::make_unique<Control::Channel>(*endpoint_);
        handle(*channel_);
        self_.name = name;
        self_.key = keys_.publicKey;
        self_.address = address;
        port_ = port;
        // Without a beacon the node still works: others reach it by address.
        if (beacon) try {
                beacon_ = std::make_unique<Control::Beacon>();
            } catch (const std::exception& failure) { beaconFailure_ = failure.what(); }
    }
    return *endpoint_;
}

std::string Network::address() { return endpoint().address(); }

std::string Network::publicKey() { return endpoint().publicKey(); }

void Network::allow(const std::string& key) { endpoint().allow(key); }

void Network::forbid(const std::string& key) {
    if (endpoint_) endpoint_->forbid(key);
}

void Network::claim(const std::string& key) {
    // Allowed first: a malformed key is refused and claims nothing.
    if (!claims_.contains(key)) allow(key);
    ++claims_[key];
}

void Network::release(const std::string& key) {
    auto found = claims_.find(key);
    if (found == claims_.end() || --found->second) return;
    claims_.erase(found);
    forbid(key);
}

std::vector<Control::PeerId> Network::strangers() const {
    std::vector<Control::PeerId> result;
    for (const auto& [id, peer] : peers_)
        if (peer.incoming && peer.state == State::Ready && !peer.adopted && !claims_.contains(peer.key))
            result.push_back(id);
    return result;
}

void Network::adopt(Control::PeerId peer) {
    if (auto found = peers_.find(peer); found != peers_.end()) found->second.adopted = true;
}

std::optional<Control::PeerId> Network::incoming(const std::string& key) const {
    for (const auto& [id, peer] : peers_)
        if (peer.incoming && peer.key == key) return id;
    return std::nullopt;
}

Control::PeerId Network::connect(const std::string& address, const std::string& key) {
    const auto id = endpoint().connect(address, key);
    auto& peer = peers_[id];
    peer.key = key;
    peer.address = address;
    peer.seen = Clock::now();
    endpoint().send(id, self_.encode());
    return id;
}

void Network::disconnect(Control::PeerId peer) {
    // The other side sees this connection leave, not go silent.
    if (auto found = peers_.find(peer); endpoint_ && found != peers_.end() && found->second.state == State::Ready)
        endpoint_->send(peer, Control::message(Bye, [](Control::Writer&) {}));
    if (channel_) channel_->fail(peer, "disconnected");
    peers_.erase(peer);
    if (endpoint_) endpoint_->disconnect(peer);
}

const Network::Peer* Network::peer(Control::PeerId id) const {
    auto found = peers_.find(id);
    return found != peers_.end() ? &found->second : nullptr;
}

Async::Result<std::string> Network::exec(Control::PeerId peer, std::string line, std::chrono::milliseconds timeout) {
    const auto* state = this->peer(peer);
    if (!state || state->state != State::Ready) {
        Async::ResultSource<std::string> source;
        source.fail(
            error<std::runtime_error>(state && !state->refusal.empty() ? state->refusal : "the node is not ready"));
        return source.result();
    }
    Control::Bytes payload;
    Control::Writer{payload}.string(line);
    return channel_->request<std::string>(peer, Exec, std::move(payload), timeout,
                                          [](Control::Reader& reader) { return reader.string(); });
}

std::string Network::dataAddress() {
    endpoint();
    return fabric_->address();
}

Async::Result<Fabric::Peer*> Network::data(Control::PeerId id) {
    const auto* state = peer(id);
    if (!state || state->state != State::Ready) return failed<Fabric::Peer*>("the node is not ready");
    auto& link = data_[state->key];
    if (link.peer && link.peer->status() != Fabric::Peer::Status::Closed) {
        Async::ResultSource<Fabric::Peer*> source;
        source.set(link.peer.get());
        return source.result();
    }
    if (link.pending) return *link.pending;
    link.peer.reset();
    link.host = hostAndPort(state->address).first;
    link.waiting = std::make_shared<Async::ResultSource<Fabric::Peer*>>();
    link.pending = link.waiting->result();
    link.asking = channel_->request<std::pair<std::string, Fabric::Token>>(
        id, Data, {}, DataTimeout, [](Control::Reader& reader) {
            auto address = reader.string();
            const auto bytes = reader.bytes();
            Fabric::Token token;
            if (bytes.size() != token.bytes.size())
                throw Lattice::Exception<Network>("a data token of {} bytes", bytes.size());
            std::memcpy(token.bytes.data(), bytes.data(), bytes.size());
            return std::pair{std::move(address), token};
        });
    return *link.pending;
}

Async::Result<void> Network::echo(Control::PeerId id, uint64_t size, uint32_t rounds) {
    const auto* state = peer(id);
    if (!state || state->state != State::Ready) return failed<void>("the node is not ready");
    Control::Bytes payload;
    Control::Writer writer{payload};
    writer.u64(size);
    writer.u32(rounds);
    return channel_->request<void>(id, DataEcho, std::move(payload), DataTimeout, [](Control::Reader&) {});
}

std::shared_ptr<Fabric::Peer> Network::dataPeer(Control::PeerId id) const {
    const auto* state = peer(id);
    const auto found = state ? data_.find(state->key) : data_.end();
    return found != data_.end() ? found->second.peer : nullptr;
}

Async::Result<void> Network::pull(Control::PeerId id, uint32_t channel, const std::string& device) {
    const auto* state = peer(id);
    if (!state || state->state != State::Ready) return failed<void>("the node is not ready");
    Control::Bytes payload;
    Control::Writer writer{payload};
    writer.u32(channel);
    writer.string(device);
    return channel_->request<void>(id, DataPull, std::move(payload), DataTimeout, [](Control::Reader&) {});
}

void Network::stopPull(Control::PeerId id, uint32_t channel) {
    const auto* state = peer(id);
    if (!state || state->state != State::Ready) return;
    channel_->send(id, Control::message(PullStop, [&](Control::Writer& writer) { writer.u32(channel); }));
}

void Network::closeData(const std::string& key, const std::string& why) {
    auto found = data_.find(key);
    if (found == data_.end()) return;
    // Those who keep it see it closed.
    if (found->second.peer) found->second.peer->close();
    if (found->second.waiting) found->second.waiting->fail(error<std::runtime_error>(why));
    data_.erase(found);
}

// Answers to our asking become connections; echoes go on, and end once nothing holds their buffers.
void Network::serveData() {
    for (auto& [key, link] : data_) {
        if (!link.asking || link.asking->status() == Async::Completion::Status::Pending) continue;
        auto answer = std::move(*link.asking);
        link.asking.reset();
        // Asked from both sides at once: the other side's asking made the connection already.
        if (!link.waiting) continue;
        try {
            const auto& [address, token] = answer.get();
            // A data endpoint bound to every interface names none: it is where the commands go.
            auto [host, port] = hostAndPort(address);
            if (host == "0.0.0.0" || host == "::") host = link.host;
            link.peer = std::make_shared<Fabric::Peer>(fabric_->connect(tcp(host, port), token));
            link.waiting->set(link.peer.get());
        } catch (...) { link.waiting->fail(std::current_exception()); }
        link.waiting.reset();
        link.pending.reset();
    }
    const auto done = [](const auto& result) {
        return result && result->status() != Async::Completion::Status::Pending;
    };
    for (auto& echo : echoes_) {
        auto found = data_.find(echo.key);
        auto* peer = found != data_.end() ? found->second.peer.get() : nullptr;
        if (!peer || peer->status() == Fabric::Peer::Status::Closed) echo.left = 0;
        if (done(echo.receiving)) {
            if (echo.receiving->status() == Async::Completion::Status::Ready && echo.left && peer)
                echo.sending = peer->send(EchoTag, std::span{echo.buffer}.first(echo.receiving->get()));
            else
                echo.left = 0;
            echo.receiving.reset();
        }
        if (done(echo.sending)) {
            if (echo.sending->status() != Async::Completion::Status::Ready || --echo.left == 0) echo.left = 0;
            echo.sending.reset();
            if (echo.left && peer) echo.receiving = peer->receive(EchoTag, echo.buffer);
        }
    }
    std::erase_if(echoes_, [](const Echo& echo) { return !echo.left && !echo.receiving && !echo.sending; });
    for (auto& sink : sinks_) sink->serve();
    std::erase_if(sinks_, [](const auto& sink) { return sink->finished(); });
}

bool Network::sendSession(Control::PeerId peer, uint64_t session, SessionPart part, std::span<const std::byte> body) {
    const auto* state = this->peer(peer);
    if (!state || state->state != State::Ready) return false;
    channel_->send(peer, Control::message(Session, [&](Control::Writer& writer) {
                       writer.u64(session);
                       writer.u8(uint8_t(part));
                       writer.bytes(body);
                   }));
    return true;
}

void Network::setSummary(Control::Bytes summary) {
    if (summary == summary_) return;
    summary_ = std::move(summary);
    for (const auto& [id, peer] : peers_)
        if (peer.state == State::Ready)
            channel_->send(id, Control::message(Summary, [&](Control::Writer& writer) { writer.bytes(summary_); }));
}

namespace {
Control::Bytes pieceMessage(const Network::Piece& piece) {
    return Control::message(PieceType, [&](Control::Writer& writer) {
        writer.string(piece.node);
        writer.u64(piece.version);
        writer.bytes(piece.bytes);
    });
}
}

void Network::setPiece(uint64_t version, Control::Bytes bytes) {
    auto& own = pieces_[name];
    if (own.version == version && own.bytes == bytes && !own.node.empty()) return;
    own = {name, version, std::move(bytes), 0, std::chrono::steady_clock::now()};
    if (!channel_) return;
    const auto message = pieceMessage(own);
    for (const auto& [id, peer] : peers_)
        if (peer.state == State::Ready) channel_->send(id, message);
}

bool Network::message(Control::PeerId peer, const std::string& text) {
    const auto* state = this->peer(peer);
    if (!state || state->state != State::Ready) return false;
    channel_->send(peer, Control::message(Note, [&](Control::Writer& writer) { writer.string(text); }));
    return true;
}

void Network::greet(Control::PeerId id, Peer& peer, const Control::Handshake& handshake) {
    peer.handshake = handshake;
    peer.address = handshake.address;
    // A node bound to every interface names none: it is where it came from.
    for (std::string_view wildcard : {"tcp://0.0.0.0:", "tcp://[::]:", "tcp://*:"})
        if (peer.address.starts_with(wildcard))
            if (auto host = endpoint().hostOf(id))
                peer.address = std::format("tcp://{}:{}", *host, peer.address.substr(wildcard.size()));
    auto conflicts = self_.conflicts(handshake);
    // Encrypted, the connection proves the key; an unencrypted incoming peer only names it.
    if (handshake.protocol == Control::Protocol) {
        if (!endpoint().encrypted() && peer.incoming)
            peer.key = handshake.key;
        else if (handshake.key != peer.key)
            conflicts.push_back("its key is not the one it is known by");
    }
    // A node not trusted here asks: nothing it sends is served until the answer.
    if (conflicts.empty() && peer.incoming && !endpoint().allows(peer.key)) {
        const auto rejected = answered_.find(peer.key);
        if (!ask)
            conflicts.push_back("key not allowed");
        else if (rejected != answered_.end() && rejected->second == Answer::Reject)
            conflicts.push_back("rejected");
        else {
            auto& request = requests_.try_emplace(peer.key, Request{.since = Clock::now()}).first->second;
            request.name = handshake.name;
            request.key = peer.key;
            request.address = peer.address;
            endpoint().send(id, Control::message(Wait, [&](Control::Writer& writer) {
                                writer.string(std::format("waits for {} to answer", name));
                            }));
            peer.refusal.clear();
            setState(id, peer, State::Asking);
            return;
        }
    }
    if (!conflicts.empty()) {
        std::string reason;
        for (const auto& conflict : conflicts) reason += (reason.empty() ? "" : "; ") + conflict;
        endpoint().send(id, Control::message(Refuse, [&](Control::Writer& writer) { writer.string(reason); }));
        peer.refusal = reason;
        setState(id, peer, State::Refused);
        return;
    }
    accept(id, peer);
}

void Network::accept(Control::PeerId id, Peer& peer) {
    // Every handshake of an incoming peer opens its session again (it may have restarted).
    if (peer.incoming) endpoint().send(id, self_.encode());
    peer.refusal.clear();
    setState(id, peer, State::Ready);
    if (!summary_.empty())
        channel_->send(id, Control::message(Summary, [&](Control::Writer& writer) { writer.bytes(summary_); }));
    // Every piece known here, but not back to where it came from.
    for (const auto& [node, piece] : pieces_)
        if (piece.from != id) channel_->send(id, pieceMessage(piece));
}

std::vector<Network::Request> Network::requests() const {
    std::vector<Request> result;
    const auto now = Clock::now();
    for (const auto& [key, request] : requests_) {
        if (now - request.since > askTimeout) continue;
        for (const auto& [id, peer] : peers_)
            if (peer.incoming && peer.key == key && peer.state == State::Asking && now - peer.seen <= 3 * silence) {
                result.push_back(request);
                break;
            }
    }
    return result;
}

void Network::revoke(const std::string& key) {
    requests_.erase(key);
    answered_[key] = Answer::Reject;
    claims_.erase(key);
    forbid(key);
    for (auto& [id, peer] : peers_) {
        if (peer.key != key || peer.state == State::Refused) continue;
        peer.refusal = "rejected";
        if (endpoint_)
            endpoint_->send(id,
                            Control::message(Refuse, [&](Control::Writer& writer) { writer.string(peer.refusal); }));
        setState(id, peer, State::Refused);
    }
}

void Network::answer(const std::string& key, Answer answer) {
    if (!requests_.erase(key)) throw Lattice::Exception<Network>("no node asks with key {}", key);
    if (answer == Answer::Reject)
        answered_[key] = Answer::Reject;
    else
        endpoint().allow(key);
    for (auto& [id, peer] : peers_) {
        if (!peer.incoming || peer.key != key || peer.state != State::Asking) continue;
        if (answer == Answer::Reject) {
            peer.refusal = "rejected";
            endpoint().send(id,
                            Control::message(Refuse, [&](Control::Writer& writer) { writer.string(peer.refusal); }));
            setState(id, peer, State::Refused);
            continue;
        }
        accept(id, peer);
    }
}

void Network::handle(Control::Channel& channel) {
    channel.onReceive = [this](Control::PeerId id) {
        auto [found, added] = peers_.try_emplace(id);
        if (added) {
            found->second.incoming = true;
            found->second.key = endpoint().keyOf(id).value_or("");
        }
        found->second.seen = Clock::now();
    };
    channel.on(Control::Handshake::Type, [this](Control::PeerId id, Control::Reader& reader) {
        greet(id, peers_.at(id), Control::Handshake::decode(reader));
    });
    channel.on(Refuse, [this](Control::PeerId id, Control::Reader& reader) {
        auto& peer = peers_.at(id);
        peer.refusal = reader.string();
        setState(id, peer, State::Refused);
    });
    channel.on(Bye, [this](Control::PeerId id, Control::Reader&) { setState(id, peers_.at(id), State::Left); });
    // That node does not trust this one yet: it asks its owner.
    channel.on(Wait, [this](Control::PeerId id, Control::Reader& reader) {
        auto& peer = peers_.at(id);
        if (peer.incoming) return;
        peer.refusal = reader.string();
        setState(id, peer, State::Asking);
    });
    channel.on(Ping, [this](Control::PeerId id, Control::Reader& reader) {
        if (peers_.at(id).state == State::Ready)
            endpoint().send(id, Control::message(Pong, [&](Control::Writer& writer) { writer.u64(reader.u64()); }));
    });
    channel.on(Pong, [this](Control::PeerId id, Control::Reader& reader) {
        const Clock::time_point sent{std::chrono::nanoseconds{reader.u64()}};
        peers_.at(id).latency = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - sent);
    });
    channel.on(Summary, [this](Control::PeerId id, Control::Reader& reader) {
        auto& peer = peers_.at(id);
        if (peer.state != State::Ready) return;
        const auto body = reader.bytes();
        peer.summary.assign(body.begin(), body.end());
    });
    channel.on(PieceType, [this](Control::PeerId id, Control::Reader& reader) {
        if (peers_.at(id).state != State::Ready) return;
        Piece piece{.node = reader.string(), .version = reader.u64()};
        const auto body = reader.bytes();
        piece.bytes.assign(body.begin(), body.end());
        if (piece.node == name || piece.node.empty()) return;
        if (auto known = pieces_.find(piece.node); known != pieces_.end() && piece.version <= known->second.version)
            return;
        piece.from = id;
        piece.received = std::chrono::steady_clock::now();
        // Newer only: a piece goes round once and stops.
        const auto message = pieceMessage(piece);
        for (const auto& [other, peer] : peers_)
            if (other != id && peer.state == State::Ready) channel_->send(other, message);
        freshPieces_.push_back(piece);
        pieces_[piece.node] = std::move(piece);
    });
    channel.on(Session, [this](Control::PeerId id, Control::Reader& reader) {
        if (peers_.at(id).state != State::Ready) return;
        SessionMessage message{.peer = id, .session = reader.u64()};
        const auto part = reader.u8();
        if (part > uint8_t(SessionPart::Closed)) return;
        message.part = SessionPart(part);
        const auto body = reader.bytes();
        message.body.assign(body.begin(), body.end());
        sessions_.push_back(std::move(message));
    });
    channel.on(Note, [this](Control::PeerId id, Control::Reader& reader) {
        auto text = reader.string();
        const auto& peer = peers_.at(id);
        if (peer.state == State::Ready && onMessage) onMessage(peer, text);
    });
    channel.onRequest(Exec, [this](Control::Channel::Request& request) {
        if (peers_.at(request.peer()).state != State::Ready) return request.refuse("handshake first");
        if (!run_) return request.refuse("no command handler on this node");
        auto reader = request.read();
        const auto line = reader.string();
        reader.finish();
        const auto output = run_(line);
        request.reply([&](Control::Writer& writer) { writer.string(output); });
    });
    // The asking node connects to the data port with a token given here, once.
    channel.onRequest(Data, [this](Control::Channel::Request& request) {
        const auto& peer = peers_.at(request.peer());
        if (peer.state != State::Ready) return request.refuse("handshake first");
        auto& link = data_[peer.key];
        const bool live = link.peer && link.peer->status() != Fabric::Peer::Status::Closed;
        // Both asked at once: the node with the smaller key keeps its own connection.
        if ((live || link.asking) && keys_.publicKey < peer.key) return request.refuse("crossed: this node connects");
        const auto token = Fabric::Token::random();
        link.peer = std::make_shared<Fabric::Peer>(fabric_->expect(token));
        request.reply([&](Control::Writer& writer) {
            writer.string(fabric_->address());
            writer.bytes(token.bytes);
        });
        if (link.waiting) {
            link.waiting->set(link.peer.get());
            link.waiting.reset();
            link.pending.reset();
        }
    });
    channel.on(PullStop, [this](Control::PeerId id, Control::Reader& reader) {
        const auto channelId = reader.u32();
        for (auto& sink : sinks_)
            if (sink->key() == peers_.at(id).key && sink->channel() == channelId) sink->stop();
    });
    channel.onRequest(DataPull, [this](Control::Channel::Request& request) {
        const auto& peer = peers_.at(request.peer());
        if (peer.state != State::Ready) return request.refuse("handshake first");
        auto reader = request.read();
        const auto channelId = reader.u32();
        const auto device = reader.string();
        reader.finish();
        Transfer::DomainAPI* domain = nullptr;
        if (!device.empty()) {
            const auto known = findDevice ? findDevice(device) : std::nullopt;
            if (!known) return request.refuse(std::format("no device '{}' here", device));
            domain = *known;
        }
        const auto found = data_.find(peer.key);
        if (found == data_.end() || !found->second.peer || found->second.peer->status() == Fabric::Peer::Status::Closed)
            return request.refuse("no data connection");
        sinks_.push_back(std::make_unique<PullSink>(peer.key, found->second.peer, channelId, domain));
        request.reply([](Control::Writer&) {});
    });
    channel.onRequest(DataEcho, [this](Control::Channel::Request& request) {
        const auto& peer = peers_.at(request.peer());
        if (peer.state != State::Ready) return request.refuse("handshake first");
        auto reader = request.read();
        const auto size = reader.u64();
        const auto rounds = reader.u32();
        reader.finish();
        const auto found = data_.find(peer.key);
        if (found == data_.end() || !found->second.peer || found->second.peer->status() == Fabric::Peer::Status::Closed)
            return request.refuse("no data connection");
        if (size > MaxEcho) return request.refuse(std::format("{} bytes is over the echo limit of {}", size, MaxEcho));
        auto& echo = echoes_.emplace_back(Echo{peer.key, std::vector<std::byte>(size), rounds});
        if (echo.left) echo.receiving = found->second.peer->receive(EchoTag, echo.buffer);
        request.reply([](Control::Writer&) {});
    });
}

void Network::setState(Control::PeerId id, Peer& peer, State state) {
    if (peer.state == state) return;
    peer.state = state;
    if (state == State::Refused) channel_->fail(id, peer.refusal);
    if (state == State::Lost) channel_->fail(id, "the node is silent");
    if (state == State::Left) channel_->fail(id, "the node left");
    // The node is as good as its best connection: ready over connecting over refused over left over lost.
    constexpr int rank[] = {3, 4, 2, 0, 1, 1, 2};
    auto best = state;
    for (const auto& [other, link] : peers_)
        if (link.key == peer.key && rank[size_t(link.state)] > rank[size_t(best)]) best = link.state;
    if (best != State::Ready) closeData(peer.key, std::format("the node is {}", stateName(best)));
    auto [last, added] = nodeStates_.try_emplace(peer.key, best);
    if (!added && last->second == best) return;
    last->second = best;
    if (onState && best != State::Connecting) onState(peer, best);
}

void Network::leave() {
    if (!endpoint_) return;
    const auto bye = Control::message(Bye, [](Control::Writer&) {});
    for (auto& [id, peer] : peers_)
        if (peer.state == State::Ready) endpoint_->send(id, bye);
}

void Network::serve() {
    // The network starts at its first use: `listen` may still change until then.
    if (!endpoint_) return;
    auto& network = *endpoint_;
    channel_->serve();
    fabric_->serve();
    serveData();
    // A measure in progress: its rounds wait for this side, one maintain per step would be what it measures.
    const auto until = std::chrono::steady_clock::now() + MeasureServe;
    while (!sinks_.empty() && std::chrono::steady_clock::now() < until) {
        channel_->serve();
        fabric_->serve();
        serveData();
    }

    const auto now = Clock::now();
    listenBeacon(now);
    // Unanswered for too long: no.
    for (auto it = requests_.begin(); it != requests_.end();)
        if (now - it->second.since > askTimeout) {
            const auto key = (it++)->first;
            answer(key, Answer::Reject);
        } else
            ++it;
    if (now >= nextPing_) {
        nextPing_ = now + pingPeriod;
        for (auto& [id, peer] : peers_) {
            if (peer.state == State::Ready) {
                if (now - peer.seen > silence) {
                    setState(id, peer, State::Lost);
                    continue;
                }
                network.send(id, Control::message(Ping, [&](Control::Writer& writer) { writer.u64(ticks(now)); }));
            } else if (!peer.incoming && peer.state != State::Refused) {
                if (peer.state == State::Connecting && now - peer.seen > silence) setState(id, peer, State::Offline);
                // Until it answers — also after a restart there, which forgets the session.
                network.send(id, self_.encode());
            }
        }
    }
}

void Network::listenBeacon(Clock::time_point now) {
    if (!beacon_) return;
    if (now >= nextAnnounce_) {
        nextAnnounce_ = now + beaconPeriod;
        beacon_->announce({.name = name, .port = port_, .key = keys_.publicKey, .instance = self_.instance});
    }
    for (auto& heard : beacon_->receive()) {
        const auto& said = heard.announcement;
        if (said.instance == self_.instance || said.key.empty()) continue;
        auto address = std::format("tcp://{}:{}", heard.host, said.port);
        auto [found, fresh] = nearby_.try_emplace(said.key);
        auto& neighbor = found->second;
        const bool silent = now - neighbor.seen > 3 * beaconPeriod;
        // A node on two networks of ours is heard at two addresses: the one in use stays while it is heard.
        if (!fresh && !silent && neighbor.address != address && neighbor.name == said.name) {
            neighbor.seen = now;
            continue;
        }
        const bool changed = fresh || silent || neighbor.address != address || neighbor.name != said.name;
        neighbor = {said.name, std::move(address), said.key, said.instance, now};
        if (changed) arrivals_.push_back(neighbor);
    }
}

std::vector<Network::Neighbor> Network::nearby() const {
    std::vector<Neighbor> result;
    const auto now = Clock::now();
    for (const auto& [key, neighbor] : nearby_)
        if (now - neighbor.seen <= 3 * beaconPeriod) result.push_back(neighbor);
    return result;
}

std::optional<std::string> Network::heard(const std::string& key) const {
    const auto found = nearby_.find(key);
    if (found == nearby_.end() || Clock::now() - found->second.seen > 3 * beaconPeriod) return std::nullopt;
    return found->second.address;
}

std::vector<Network::Neighbor> Network::arrivals() { return std::exchange(arrivals_, {}); }

}
