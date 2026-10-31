#include "Network.hpp"

#include <format>
#include <random>

namespace Nodes {

namespace {

using Clock = std::chrono::steady_clock;

// Messages after the channel's own types; Exec is a request.
enum Type : uint16_t { Refuse = 16, Ping = 17, Pong = 18, Note = 19, Bye = 20 };
enum Kind : uint16_t { Exec = 1 };

uint64_t ticks(Clock::time_point time) {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
}

template<class Error>
std::exception_ptr error(std::string text) {
    return std::make_exception_ptr(Error(std::move(text)));
}

}

Network::Network(std::string name, std::vector<Control::PackageVersion> packages, Run run, KeysSource keys)
    : name(std::move(name)), keysSource_(std::move(keys)), run_(std::move(run)) {
    self_.instance = std::random_device{}() | (uint64_t(std::random_device{}()) << 32);
    self_.packages = std::move(packages);
}

Control::Endpoint& Network::endpoint() {
    if (!endpoint_) {
        keys_ = keysSource_();
        endpoint_ = std::make_unique<Control::Endpoint>(keys_, listen, encrypt);
        channel_ = std::make_unique<Control::Channel>(*endpoint_);
        handle(*channel_);
        self_.name = name;
        self_.key = keys_.publicKey;
        self_.address = endpoint_->address();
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
        if (!endpoint().encrypted() && peer.incoming) {
            peer.key = handshake.key;
            if (!endpoint().allows(peer.key)) conflicts.push_back("key not allowed");
        } else if (handshake.key != peer.key)
            conflicts.push_back("its key is not the one it is known by");
    }
    if (!conflicts.empty()) {
        std::string reason;
        for (const auto& conflict : conflicts) reason += (reason.empty() ? "" : "; ") + conflict;
        endpoint().send(id, Control::message(Refuse, [&](Control::Writer& writer) { writer.string(reason); }));
        peer.refusal = reason;
        setState(id, peer, State::Refused);
        return;
    }
    // Every handshake of an incoming peer opens its session again (it may have restarted).
    if (peer.incoming) endpoint().send(id, self_.encode());
    peer.refusal.clear();
    setState(id, peer, State::Ready);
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
    channel.on(Ping, [this](Control::PeerId id, Control::Reader& reader) {
        if (peers_.at(id).state == State::Ready)
            endpoint().send(id, Control::message(Pong, [&](Control::Writer& writer) { writer.u64(reader.u64()); }));
    });
    channel.on(Pong, [this](Control::PeerId id, Control::Reader& reader) {
        const Clock::time_point sent{std::chrono::nanoseconds{reader.u64()}};
        peers_.at(id).latency = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - sent);
    });
    channel.on(Note, [this](Control::PeerId id, Control::Reader& reader) {
        auto text = reader.string();
        const auto& peer = peers_.at(id);
        if (peer.state == State::Ready && onMessage) onMessage(peer, text);
    });
    channel.onRequest(Exec, [this](Control::Channel::Request& request) {
        if (peers_.at(request.peer()).state != State::Ready) return request.refuse("handshake first");
        auto reader = request.read();
        const auto line = reader.string();
        reader.finish();
        const auto output = run_(line);
        request.reply([&](Control::Writer& writer) { writer.string(output); });
    });
}

void Network::setState(Control::PeerId id, Peer& peer, State state) {
    if (peer.state == state) return;
    peer.state = state;
    if (state == State::Refused) channel_->fail(id, peer.refusal);
    if (state == State::Lost) channel_->fail(id, "the node is silent");
    if (state == State::Left) channel_->fail(id, "the node left");
    // The node is as good as its best connection: ready over connecting over refused over left over lost.
    constexpr int rank[] = {3, 4, 2, 0, 1, 1};
    auto best = state;
    for (const auto& [other, link] : peers_)
        if (link.key == peer.key && rank[size_t(link.state)] > rank[size_t(best)]) best = link.state;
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

    const auto now = Clock::now();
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

}
