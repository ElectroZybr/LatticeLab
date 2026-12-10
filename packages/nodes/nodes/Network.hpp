#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include <async/Result.hpp>
#include <control/Beacon.hpp>
#include <control/Channel.hpp>
#include <control/Endpoint.hpp>
#include <control/Handshake.hpp>
#include <fabric/Endpoint.hpp>

namespace Transfer {
class DomainAPI;
}

namespace Nodes {

class PullSink;

/**
 @brief This node in the network of nodes: listens, connects, answers and asks.

 Every connection starts with a handshake both ways; an incompatible peer is refused with the
 reasons. Ready peers are pinged for latency; silence beyond the timeout marks a peer lost.
 `exec` runs a command line on a peer and resolves with its output or fails on timeout. Bulk
 data goes by its own connection (Fabric), asked for over the commands' one. Only the owner
 thread uses it: `serve` from its maintain.
*/
class Network {
public:
    /// Runs a command line of a peer here and returns what it printed.
    using Run = std::function<std::string(std::string_view line)>;

    /// Lost — silent past `silence`; Left — said goodbye; Offline — a connection not made within
    /// `silence` (the node is not running). All come back with its next handshake. Asking — a node
    /// not trusted here waits for an answer to its request; there — this one waits for it.
    enum class State { Connecting, Ready, Refused, Lost, Left, Offline, Asking };
    static std::string_view stateName(State state) {
        constexpr std::string_view names[] = {"connecting", "up", "refused", "lost", "left", "offline", "asking"};
        return names[size_t(state)];
    }

    struct Peer {
        State state = State::Connecting;
        bool incoming = false;
        std::string key;
        Control::Handshake handshake;
        /// Where it can be reached: its address, a wildcard host replaced by where it came from.
        std::string address;
        std::string refusal;
        std::optional<std::chrono::microseconds> latency;
        std::chrono::steady_clock::time_point seen;
        /// A known node was made of it: no longer a stranger, even before that node claims its key.
        bool adopted = false;
        /// What it said about itself last (Summary), when ready.
        Control::Bytes summary;
    };

    /// A node heard in the local network: where it listens, as its beacon says.
    struct Neighbor {
        std::string name;
        std::string address;
        std::string key;
        uint64_t instance = 0;
        std::chrono::steady_clock::time_point seen;
    };

    /// The node's key pair, asked for when the network starts.
    using KeysSource = std::function<Control::Keys()>;

    Network(std::string name, std::vector<Control::PackageVersion> packages, Run run, KeysSource keys);
    Network(Network&&);
    ~Network();

    /// This node for its peers and in the tree: fixed when the node is built.
    const std::string name;
    /// Where to listen; read when the network starts.
    std::string listen = "tcp://127.0.0.1:*";
    /// CurveZMQ on commands; read when the network starts. Off — no proof of keys: anyone who
    /// reaches `listen` may name an allowed key. Peers must agree, or they never connect.
    bool encrypt = true;
    /// Announces this node to the local network and hears the others; read when the network starts.
    bool beacon = true;
    /// The port of data connections; 0 — the port of `listen` plus one, any free one when `listen`
    /// takes any. Read when the network starts.
    int dataPort = 0;
    /// A node not trusted here may connect and ask (requests); off — it is refused at once. Read
    /// when the network starts.
    bool ask = true;
    /// How long a request waits for its answer.
    std::chrono::minutes askTimeout{10};
    std::chrono::milliseconds beaconPeriod{2000};
    std::chrono::milliseconds pingPeriod{1000};
    std::chrono::milliseconds silence{5000};

    /// Listens on `listen`; a port that cannot be taken fails with the address and why. Every
    /// other call starts the network too when it has not started.
    void start();

    std::string address();
    std::string publicKey();
    void allow(const std::string& key);
    void forbid(const std::string& key);
    /// A known node holds `key`: allowed, and its peer is no stranger.
    void claim(const std::string& key);
    void release(const std::string& key);
    /// Nodes heard lately (three beacon periods), whatever their trust.
    std::vector<Neighbor> nearby() const;
    /// Where the node with `key` listens, when it was heard lately.
    std::optional<std::string> heard(const std::string& key) const;
    /// Nodes heard for the first time, again after silence, or at another address since the last call.
    std::vector<Neighbor> arrivals();
    /// Why this node has no beacon; empty when it has one or it is off.
    const std::string& beaconFailure() const noexcept { return beaconFailure_; }

    /// A node not trusted here that connected and waits for an answer.
    struct Request {
        std::string name;
        std::string key;
        std::string address;
        std::chrono::steady_clock::time_point since;
    };
    /// Requests whose nodes are still there and still within askTimeout.
    std::vector<Request> requests() const;
    /// Reject — refused, and again until this node stops; Once and Trust — served from now on (the
    /// file of a trusted node is its owner's to keep).
    enum class Answer { Reject, Once, Trust };
    void answer(const std::string& key, Answer answer);
    /// Trusted no more: its connections are refused now and its knocks until this node stops.
    void revoke(const std::string& key);

    /// A known node holds `key`.
    bool trusted(const std::string& key) const { return claims_.contains(key); }

    /// Ready peers that connected here with a key no known node holds.
    std::vector<Control::PeerId> strangers() const;
    void adopt(Control::PeerId peer);

    Control::PeerId connect(const std::string& address, const std::string& key);
    void disconnect(Control::PeerId peer);

    const Peer* peer(Control::PeerId id) const;
    /// The peer that connected here with `key`, if any.
    std::optional<Control::PeerId> incoming(const std::string& key) const;
    const std::unordered_map<Control::PeerId, Peer>& peers() const noexcept { return peers_; }

    /// Where data connections are accepted: host and the port actually taken.
    std::string dataAddress();
    /// The data connection to the node of a ready `peer`: asked for over the commands' connection
    /// the first time, then one per node, shared by every caller — tags tell them apart, Nodes
    /// keeps 0–15. It closes when the node is ready no more. Not encrypted.
    Async::Result<Fabric::Peer*> data(Control::PeerId peer);
    /// That node echoes `rounds` messages of `size` bytes back over the data connection (tag
    /// EchoTag); resolves once it waits for the first.
    Async::Result<void> echo(Control::PeerId peer, uint64_t size, uint32_t rounds);
    /// The data connection as `data` made it, for whoever keeps it longer than one operation; empty — none.
    std::shared_ptr<Fabric::Peer> dataPeer(Control::PeerId peer) const;
    /// That node takes the versions published on `channel` of the data connection and says of each with
    /// a message of tag PullSink::Tag; resolves once it waits for them. `device` — where on that node
    /// they go on to; empty — its host memory.
    Async::Result<void> pull(Control::PeerId peer, uint32_t channel, const std::string& device = {});
    /// A channel of the data connection no other measure or carry of this node uses.
    uint32_t nextChannel() noexcept { return ++lastChannel_; }
    /// The domain of a device here: null — host memory, nullopt — no such device. Empty — no devices.
    std::function<std::optional<Transfer::DomainAPI*>(std::string_view)> findDevice;
    void stopPull(Control::PeerId peer, uint32_t channel);
    /// The data connection to the node with `key` closes; its results in flight fail on the next serve.
    void closeData(const std::string& key, const std::string& why);
    static constexpr Fabric::Tag EchoTag = 1;

    /// Sets or replaces the handler called for `run` and remote `Exec` requests.
    void setRun(Run run) { run_ = std::move(run); }

    /// Output of `line` run here, as a peer's command line runs.
    std::string run(std::string_view line) {
        if (!run_) throw std::runtime_error("no command handler on this node");
        return run_(line);
    }

    /// Output of `line` run on `peer`; fails when the peer refuses or is silent past `timeout`
    /// (Control::Channel::Timeout).
    Async::Result<std::string> exec(Control::PeerId peer, std::string line, std::chrono::milliseconds timeout);

    /// A CLI session between two nodes: the side that opens it sends Open, its lines and its
    /// completions and Close; the side that serves it answers with what its CLI shows.
    enum class SessionPart : uint8_t { Open, Line, Complete, Close, Text, Path, Menu, Status, Completion, Closed };
    struct SessionMessage {
        Control::PeerId peer = 0;
        uint64_t session = 0;
        SessionPart part = SessionPart::Text;
        Control::Bytes body;
    };
    /// Session messages from ready peers since the last call.
    std::vector<SessionMessage> sessionMessages() { return std::exchange(sessions_, {}); }
    /// False when the peer is not ready.
    bool sendSession(Control::PeerId peer, uint64_t session, SessionPart part, std::span<const std::byte> body = {});

    /// What this node says about itself (Summary): to every ready peer when it changes, and to a
    /// peer when its connection becomes ready.
    void setSummary(Control::Bytes summary);

    /// A node's piece of the topology as bytes (the composition encodes it): this node's own, or one
    /// told by a peer — newer versions go on to the other ready peers, never back where they came from.
    struct Piece {
        std::string node;
        uint64_t version = 0;
        Control::Bytes bytes;
        /// The peer it came from; 0 — this node's own.
        Control::PeerId from = 0;
        std::chrono::steady_clock::time_point received;
    };
    /// This node's piece; a new version goes to every ready peer, and to each when it becomes ready.
    void setPiece(uint64_t version, Control::Bytes bytes);
    /// Pieces of other nodes that came newer since the last call.
    std::vector<Piece> pieces() { return std::exchange(freshPieces_, {}); }
    /// Pieces known now, by node.
    const std::unordered_map<std::string, Piece>& knownPieces() const noexcept { return pieces_; }
    /// The node's piece is forgotten here: the node is lost or gone.
    void dropPiece(const std::string& node) { pieces_.erase(node); }

    /// Shows `text` on `peer` (its log); false when the peer is not ready.
    bool message(Control::PeerId peer, const std::string& text);
    /// Where a peer's message goes: this node's log by default.
    std::function<void(const Peer&, const std::string&)> onMessage;
    /// A node became ready, was refused, went silent or left. One node may have two connections
    /// (each side connects to the other): it is called with the best of them, when that changes.
    std::function<void(const Peer&, State)> onState;

    /// Says goodbye to every ready peer: they see this node left at once, not after the silence.
    void leave();

    /// Sends what is queued, handles what arrived, pings, expires requests. Never waits.
    void serve();

private:
    Control::Endpoint& endpoint();
    /// The handlers of the channel: peers' messages and requests.
    void handle(Control::Channel& channel);
    void greet(Control::PeerId peer, Peer& state, const Control::Handshake& handshake);
    void accept(Control::PeerId id, Peer& peer);
    void setState(Control::PeerId id, Peer& peer, State state);
    void listenBeacon(std::chrono::steady_clock::time_point now);
    void serveData();

    /// The data connection to one node; `waiting` — callers of `data` until it is made.
    struct DataLink {
        std::shared_ptr<Fabric::Peer> peer;
        std::string host;
        std::optional<Async::Result<std::pair<std::string, Fabric::Token>>> asking;
        std::shared_ptr<Async::ResultSource<Fabric::Peer*>> waiting;
        std::optional<Async::Result<Fabric::Peer*>> pending;
    };
    /// Messages echoed back to a node; its buffer lives until no operation holds it.
    struct Echo {
        std::string key;
        std::vector<std::byte> buffer;
        uint32_t left = 0;
        std::optional<Async::Result<size_t>> receiving;
        std::optional<Async::Result<void>> sending;
    };

    KeysSource keysSource_;
    Control::Keys keys_;
    Control::Handshake self_;
    Run run_;
    std::unique_ptr<Control::Endpoint> endpoint_;
    std::unique_ptr<Control::Channel> channel_;
    // Destroyed first: the endpoint closes and finishes every operation before buffers go.
    std::vector<Echo> echoes_;
    std::vector<std::unique_ptr<PullSink>> sinks_;
    uint32_t lastChannel_ = 0;
    std::unordered_map<std::string, DataLink> data_;
    std::unique_ptr<Fabric::Endpoint> fabric_;
    std::unordered_map<Control::PeerId, Peer> peers_;
    std::unordered_map<std::string, size_t> claims_;
    std::unordered_map<std::string, State> nodeStates_;
    std::chrono::steady_clock::time_point nextPing_{};
    std::unique_ptr<Control::Beacon> beacon_;
    std::string beaconFailure_;
    uint16_t port_ = 0;
    std::chrono::steady_clock::time_point nextAnnounce_{};
    std::unordered_map<std::string, Neighbor> nearby_;
    std::unordered_map<std::string, Request> requests_;
    std::unordered_map<std::string, Answer> answered_;
    std::vector<SessionMessage> sessions_;
    Control::Bytes summary_;
    std::unordered_map<std::string, Piece> pieces_;
    std::vector<Piece> freshPieces_;
    std::vector<Neighbor> arrivals_;
};

}
