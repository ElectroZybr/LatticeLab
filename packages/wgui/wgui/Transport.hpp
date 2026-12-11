#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Wgui {

// Loopback WebSocket server. Network threads only move messages; the owner reads events and sends from its own thread.
class Transport final {
public:
    struct Event {
        enum class Kind { Connected, Text, Binary, Closed };
        Kind kind = Kind::Text;
        uint64_t client = 0;
        std::string text;
    };

    explicit Transport(std::string token);
    ~Transport();

    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;

    uint16_t port() const noexcept;

    // Everything received since the last call, in order.
    std::vector<Event> receive();

    // Never waits for the network: a client that stops reading is disconnected.
    void send(uint64_t client, std::string text);
    void sendBinary(uint64_t client, std::string bytes);

private:
    void enqueue(uint64_t client, std::string text, bool binary);

    struct State;
    std::unique_ptr<State> state_;
};

}
