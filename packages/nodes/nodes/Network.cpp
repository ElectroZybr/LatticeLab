#include "Network.hpp"

#include <format>
#include <random>

namespace Nodes {

namespace {

using Clock = std::chrono::steady_clock;

// Types after Control::Handshake::Type = 1.
enum Type : uint16_t { Refuse = 2, Ping = 3, Pong = 4, Exec = 5, Reply = 6, Note = 7, Bye = 8 };

uint64_t ticks(Clock::time_point time) {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
}

template<class Error>
std::exception_ptr error(std::string text) {
    return std::make_exception_ptr(Error(std::move(text)));
}

}

Network::Network(std::string name, std::vector<Control::PackageVersion> packages, Run run, KeysSource keys)
    : run_(std::move(run)), keysSource_(std::move(keys)) {
    self_.instance = std::random_device{}() | (uint64_t(std::random_device{}()) << 32);
    this->name = std::move(name);
    self_.packages = std::move(packages);
}

Control::Endpoint& Network::endpoint() {
    if (!endpoint_) {
        keys_ = keysSource_();
        endpoint_ = std::make_unique<Control::Endpoint>(keys_, listen);
        self_.name = name;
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
    if (claims_[key]++ == 0) allow(key);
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
    failRequests(peer, "disconnected");
    peers_.erase(peer);
    if (endpoint_) endpoint_->disconnect(peer);
}

const Network::Peer* Network::peer(Control::PeerId id) const {
    auto found = peers_.find(id);
    return found != peers_.end() ? &found->second : nullptr;
}

Async::Result<std::string> Network::exec(Control::PeerId peer, std::string line, std::chrono::milliseconds timeout) {
    auto source = std::make_shared<Async::ResultSource<std::string>>();
    auto result = source->result();
    const auto* state = this->peer(peer);
    if (!state || state->state != State::Ready) {
        source->fail(
            error<std::runtime_error>(state && !state->refusal.empty() ? state->refusal : "the node is not ready"));
        return result;
    }
    const auto id = nextRequest_++;
    endpoint().send(peer, Control::message(Exec, [&](Control::Writer& writer) {
                        writer.u64(id);
                        writer.string(line);
                    }));
    const auto deadline = Clock::now() + timeout;
    requests_.emplace(id, Request{peer, source, deadline});
    deadlines_.emplace(deadline, id);
    return result;
}

bool Network::message(Control::PeerId peer, const std::string& text) {
    const auto* state = this->peer(peer);
    if (!state || state->state != State::Ready) return false;
    return endpoint().send(peer, Control::message(Note, [&](Control::Writer& writer) { writer.string(text); }));
}

void Network::greet(Control::PeerId id, Peer& peer, const Control::Handshake& handshake) {
    peer.handshake = handshake;
    peer.address = handshake.address;
    // A node bound to every interface names none: it is where it came from.
    for (std::string_view wildcard : {"tcp://0.0.0.0:", "tcp://[::]:", "tcp://*:"})
        if (peer.address.starts_with(wildcard))
            if (auto host = endpoint().hostOf(id))
                peer.address = std::format("tcp://{}:{}", *host, peer.address.substr(wildcard.size()));
    const auto conflicts = self_.conflicts(handshake);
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

void Network::handle(const Control::Message& message) {
    auto [found, added] = peers_.try_emplace(message.peer);
    auto& peer = found->second;
    if (added) {
        peer.incoming = true;
        peer.key = endpoint().keyOf(message.peer).value_or("");
    }
    peer.seen = Clock::now();

    Control::Reader reader{message.bytes};
    switch (reader.u16()) {
    case Control::Handshake::Type: greet(message.peer, peer, Control::Handshake::decode(reader)); break;
    case Refuse:
        peer.refusal = reader.string();
        setState(message.peer, peer, State::Refused);
        break;
    case Bye: setState(message.peer, peer, State::Left); break;
    case Ping:
        if (peer.state == State::Ready)
            endpoint().send(message.peer,
                            Control::message(Pong, [&](Control::Writer& writer) { writer.u64(reader.u64()); }));
        break;
    case Pong: {
        const Clock::time_point sent{std::chrono::nanoseconds{reader.u64()}};
        peer.latency = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - sent);
        break;
    }
    case Exec: {
        const auto id = reader.u64();
        const auto line = reader.string();
        bool ok = peer.state == State::Ready;
        std::string text = "handshake first";
        if (ok) try {
                text = run_(line);
            } catch (const std::exception& failure) {
                ok = false;
                text = failure.what();
            }
        endpoint().send(message.peer, Control::message(Reply, [&](Control::Writer& writer) {
                            writer.u64(id);
                            writer.boolean(ok);
                            writer.string(text);
                        }));
        break;
    }
    case Note: {
        auto text = reader.string();
        if (peer.state == State::Ready && onMessage) onMessage(peer, text);
        break;
    }
    case Reply: {
        const auto id = reader.u64();
        const bool ok = reader.boolean();
        auto text = reader.string();
        auto request = requests_.find(id);
        // An answer after its deadline finds nothing.
        if (request == requests_.end()) break;
        auto [first, last] = deadlines_.equal_range(request->second.deadline);
        for (auto it = first; it != last; ++it)
            if (it->second == id) {
                deadlines_.erase(it);
                break;
            }
        if (ok)
            request->second.source->set(std::move(text));
        else
            request->second.source->fail(error<std::runtime_error>(std::move(text)));
        requests_.erase(request);
        break;
    }
    default: break;
    }
}

void Network::setState(Control::PeerId id, Peer& peer, State state) {
    if (peer.state == state) return;
    peer.state = state;
    if (state == State::Refused) failRequests(id, peer.refusal);
    if (state == State::Lost) failRequests(id, "the node is silent");
    if (state == State::Left) failRequests(id, "the node left");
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

void Network::failRequests(Control::PeerId peer, const std::string& reason) {
    for (auto it = requests_.begin(); it != requests_.end();)
        if (it->second.peer == peer) {
            it->second.source->fail(error<std::runtime_error>(reason));
            it = requests_.erase(it);
        } else
            ++it;
    std::erase_if(deadlines_, [&](const auto& entry) { return !requests_.contains(entry.second); });
}

void Network::serve() {
    // The network starts at its first use: `listen` may still change until then.
    if (!endpoint_) return;
    auto& network = *endpoint_;
    while (auto message = network.receive()) try {
            handle(*message);
        } catch (const std::exception&) {
            // A corrupt message is dropped; the connection stays.
        }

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

    while (!deadlines_.empty() && deadlines_.begin()->first <= now) {
        const auto id = deadlines_.begin()->second;
        deadlines_.erase(deadlines_.begin());
        if (auto request = requests_.find(id); request != requests_.end()) {
            request->second.source->fail(error<Timeout>("no answer in time"));
            requests_.erase(request);
        }
    }
}

}
