#include <lattice-test/Tests.hpp>

#include <atomic>
#include <chrono>
#include <glm/glm.hpp>
#include <ixwebsocket/IXWebSocket.h>
#include <memory>
#include <string>
#include <vector>
#include <thread>

#include <stdio/Json.hpp>
#include <wgui/Json.hpp>
#include <wgui/Transport.hpp>

using namespace std::chrono_literals;

namespace {

template<class Predicate>
bool eventually(Predicate&& predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return predicate();
}

struct Peer {
    ix::WebSocket socket;
    std::atomic<bool> open = false, closed = false;

    Peer(uint16_t port, const std::string& token, const std::string& origin = "wgui://app") {
        socket.setExtraHeaders({{"Origin", origin}});
        socket.setUrl("ws://127.0.0.1:" + std::to_string(port) + "/?token=" + token);
        socket.disableAutomaticReconnection();
        socket.setOnMessageCallback([this](const ix::WebSocketMessagePtr& message) {
            if (message->type == ix::WebSocketMessageType::Open) open = true;
            if (message->type == ix::WebSocketMessageType::Close) closed = true;
        });
        socket.start();
    }
};

}

TEST(Wgui_ValueRoundTrip, Lattice::Fixture) {
    const Lattice::Value vector{glm::vec3(1.f, 2.f, 3.f)};
    const auto restored = Wgui::fromJson(StdIo::toJson(vector), vector);
    REQUIRE(restored.has_value());
    CHECK(restored->get<glm::vec3>() == glm::vec3(1.f, 2.f, 3.f));
}

TEST(Wgui_ValueFollowsShape, Lattice::Fixture) {
    const auto integral = Wgui::fromJson(nlohmann::json(2), Lattice::Value(1.5));
    REQUIRE(integral.has_value());
    CHECK(integral->is<double>());
    CHECK(!Wgui::fromJson(nlohmann::json("text"), Lattice::Value(int64_t{1})).has_value());
    CHECK(!Wgui::fromJson(nlohmann::json::array({1, 2}), Lattice::Value(glm::vec3(0.f))).has_value());
}

TEST(Wgui_WrongTokenIsRefused, Lattice::Fixture) {
    Wgui::Transport transport("secret");
    Peer peer(transport.port(), "guess");
    CHECK(eventually([&] { return peer.closed.load(); }));
    bool reported = false;
    for (const auto& event : transport.receive()) reported |= event.kind == Wgui::Transport::Event::Kind::Connected;
    CHECK(!reported);
}

TEST(Wgui_ForeignOriginIsRefused, Lattice::Fixture) {
    Wgui::Transport transport("secret");
    Peer peer(transport.port(), "secret", "https://example.com");
    CHECK(eventually([&] { return peer.closed.load(); }));
    bool reported = false;
    for (const auto& event : transport.receive()) reported |= event.kind == Wgui::Transport::Event::Kind::Connected;
    CHECK(!reported);
}

TEST(Wgui_MessagesReachTheOwnerInOrder, Lattice::Fixture) {
    Wgui::Transport transport("secret");
    Peer peer(transport.port(), "secret");
    REQUIRE(eventually([&] { return peer.open.load(); }));
    peer.socket.sendText("one");
    peer.socket.sendText("two");
    std::vector<std::string> received;
    CHECK(eventually([&] {
        for (const auto& event : transport.receive())
            if (event.kind == Wgui::Transport::Event::Kind::Text) received.push_back(event.text);
        return received.size() == 2;
    }));
    REQUIRE(received.size() == 2);
    CHECK(received[0] == "one");
    CHECK(received[1] == "two");
    peer.socket.stop();
}

TEST(Wgui_StopsWithAConnectedClient, Lattice::Fixture) {
    auto transport = std::make_unique<Wgui::Transport>("secret");
    Peer peer(transport->port(), "secret");
    REQUIRE(eventually([&] { return peer.open.load(); }));
    uint64_t client = 0;
    REQUIRE(eventually([&] {
        for (const auto& event : transport->receive())
            if (event.kind == Wgui::Transport::Event::Kind::Connected) client = event.client;
        return client != 0;
    }));
    transport->send(client, "hello");
    transport.reset();
    CHECK(eventually([&] { return peer.closed.load(); }));
    peer.socket.stop();
}
