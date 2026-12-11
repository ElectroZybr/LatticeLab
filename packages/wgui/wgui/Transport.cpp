#include "Transport.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <ixwebsocket/IXWebSocketServer.h>
#include <lattice-tools/Exception.hpp>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>
#include <utility>

namespace Wgui {
namespace {
using Error = Lattice::Exception<Transport>;

constexpr int PortAttempts = 64;
constexpr int FirstEphemeralPort = 49152;
constexpr int LastEphemeralPort = 65535;
constexpr int SendTimeoutSeconds = 5;
constexpr int NoPing = -1;
constexpr size_t QueueLimit = 64 * 1024 * 1024;

bool sameText(const std::string& left, const std::string& right) {
    if (left.size() != right.size()) return false;
    unsigned char difference = 0;
    for (size_t i = 0; i < left.size(); ++i) difference |= static_cast<unsigned char>(left[i] ^ right[i]);
    return difference == 0;
}

// The page is served by Electron under wgui:// or by the development server; other sites must not reach the loopback
// port.
bool allowedOrigin(const ix::WebSocketHttpHeaders& headers) {
    const auto origin = headers.find("Origin");
    if (origin == headers.end()) return true;
    const std::string& value = origin->second;
    return value == "wgui://app" || value.starts_with("http://127.0.0.1:") || value.starts_with("http://localhost:");
}
}

struct Transport::State {
    struct Outgoing {
        uint64_t client;
        std::string text;
        bool binary = false;
    };

    std::string expectedUri;
    std::unique_ptr<ix::WebSocketServer> server;
    uint16_t port = 0;

    std::mutex mutex;
    std::vector<Event> incoming;
    std::unordered_map<uint64_t, std::weak_ptr<ix::WebSocket>> clients;
    uint64_t nextClient = 1;

    std::condition_variable wake;
    std::deque<Outgoing> outgoing;
    size_t queued = 0;
    bool stopping = false;
    std::thread sender;

    void push(Event::Kind kind, uint64_t client, std::string text = {}) {
        std::lock_guard lock(mutex);
        incoming.push_back({kind, client, std::move(text)});
    }

    void onMessage(const std::weak_ptr<ix::WebSocket>& socket, uint64_t& client,
                   const ix::WebSocketMessagePtr& message) {
        if (message->type == ix::WebSocketMessageType::Open) {
            if (!sameText(message->openInfo.uri, expectedUri) || !allowedOrigin(message->openInfo.headers)) {
                if (const auto open = socket.lock()) open->close(4401, "unauthorized");
                return;
            }
            std::lock_guard lock(mutex);
            client = nextClient++;
            clients[client] = socket;
            incoming.push_back({Event::Kind::Connected, client, {}});
        } else if (client && message->type == ix::WebSocketMessageType::Message) {
            push(message->binary ? Event::Kind::Binary : Event::Kind::Text, client, message->str);
        } else if (client && message->type == ix::WebSocketMessageType::Close) {
            {
                std::lock_guard lock(mutex);
                clients.erase(client);
            }
            push(Event::Kind::Closed, client);
            client = 0;
        }
    }

    void sendLoop() {
        std::unique_lock lock(mutex);
        while (true) {
            wake.wait(lock, [this] { return stopping || !outgoing.empty(); });
            if (stopping) return;
            Outgoing next = std::move(outgoing.front());
            outgoing.pop_front();
            queued -= next.text.size();
            const auto found = clients.find(next.client);
            const auto socket = found == clients.end() ? nullptr : found->second.lock();
            lock.unlock();
            if (socket && next.binary)
                socket->sendBinary(next.text);
            else if (socket)
                socket->sendUtf8Text(next.text);
            lock.lock();
        }
    }
};

Transport::Transport(std::string token) : state_(std::make_unique<State>()) {
    ix::initNetSystem();
    state_->expectedUri = "/?token=" + token;
    std::mt19937 random{std::random_device{}()};
    std::uniform_int_distribution<int> ports(FirstEphemeralPort, LastEphemeralPort);
    for (int attempt = 0; attempt < PortAttempts && !state_->port; ++attempt) {
        const int port = ports(random);
        auto server = std::make_unique<ix::WebSocketServer>(
            port, "127.0.0.1", ix::SocketServer::kDefaultTcpBacklog, ix::SocketServer::kDefaultMaxConnections,
            ix::WebSocketServer::kDefaultHandShakeTimeoutSecs, ix::SocketServer::kDefaultAddressFamily, NoPing,
            SendTimeoutSeconds);
        server->disablePerMessageDeflate();
        if (!server->listen().first) continue;
        state_->server = std::move(server);
        state_->port = static_cast<uint16_t>(port);
    }
    if (!state_->port) throw Error("Could not bind a loopback port for the GUI");

    state_->server->setOnConnectionCallback(
        [state = state_.get()](std::weak_ptr<ix::WebSocket> socket, std::shared_ptr<ix::ConnectionState>) {
            const auto open = socket.lock();
            if (!open) return;
            open->setOnMessageCallback(
                [state, socket, client = uint64_t{0}](const ix::WebSocketMessagePtr& message) mutable {
                    state->onMessage(socket, client, message);
                });
        });
    state_->sender = std::thread([state = state_.get()] { state->sendLoop(); });
    state_->server->start();
}

Transport::~Transport() {
    state_->server->stop();
    {
        std::lock_guard lock(state_->mutex);
        state_->stopping = true;
    }
    state_->wake.notify_all();
    state_->sender.join();
    ix::uninitNetSystem();
}

uint16_t Transport::port() const noexcept { return state_->port; }

std::vector<Transport::Event> Transport::receive() {
    std::lock_guard lock(state_->mutex);
    return std::exchange(state_->incoming, {});
}

void Transport::send(uint64_t client, std::string text) { enqueue(client, std::move(text), false); }

void Transport::sendBinary(uint64_t client, std::string bytes) { enqueue(client, std::move(bytes), true); }

void Transport::enqueue(uint64_t client, std::string text, bool binary) {
    std::shared_ptr<ix::WebSocket> overloaded;
    {
        std::lock_guard lock(state_->mutex);
        const auto found = state_->clients.find(client);
        if (found == state_->clients.end()) return;
        if (state_->queued + text.size() > QueueLimit) {
            overloaded = found->second.lock();
        } else {
            state_->queued += text.size();
            state_->outgoing.push_back({client, std::move(text), binary});
        }
    }
    if (overloaded)
        overloaded->close(4408, "client is not reading");
    else
        state_->wake.notify_one();
}

}
