#include "Network.hpp"

#include <format>
#include <random>

#include <lattice-tools/Exception.hpp>

namespace Nodes {

namespace {

using Clock = std::chrono::steady_clock;

// Messages after the channel's own types; Exec is a request.
enum Type : uint16_t { Refuse = 16, Ping = 17, Pong = 18, Note = 19, Bye = 20, Wait = 21, Session = 22, Summary = 23 };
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

void Network::start() { endpoint(); }

Control::Endpoint& Network::endpoint() {
    if (!endpoint_) {
        keys_ = keysSource_();
        try {
            endpoint_ = std::make_unique<Control::Endpoint>(keys_, listen, encrypt);
        } catch (const std::exception& failure) {
            // The endpoint names the address and why; where to change it is ours to say.
            throw Lattice::Exception<Network>("{} (listen in user/nodes/self.toml)", failure.what());
        }
        endpoint_->admitStrangers(ask);
        channel_ = std::make_unique<Control::Channel>(*endpoint_);
        handle(*channel_);
        self_.name = name;
        self_.key = keys_.publicKey;
        self_.address = endpoint_->address();
        port_ = uint16_t(std::stoul(self_.address.substr(self_.address.rfind(':') + 1)));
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
    constexpr int rank[] = {3, 4, 2, 0, 1, 1, 2};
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
