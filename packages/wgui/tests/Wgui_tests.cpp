#include <lattice-test/Tests.hpp>

#include <atomic>
#include <chrono>
#include <cstring>
#include <glm/glm.hpp>
#include <ixwebsocket/IXWebSocket.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <thread>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <actions/ActionRouter.hpp>
#include <nlohmann/json.hpp>
#include <stdio/Json.hpp>
#include <Lattice/kernel/BasicTable.hpp>
#include <wgui/Bridge.hpp>
#include <wgui/Inspector.hpp>
#include <wgui/Json.hpp>
#include <wgui/PageInput.hpp>
#include <wgui/Panel.hpp>
#include <wgui/TerminalStream.hpp>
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
    std::mutex mutex;
    std::vector<std::string> messages;
    std::vector<std::string> binaries;

    Peer(uint16_t port, const std::string& token, const std::string& origin = "wgui://app") {
        socket.setExtraHeaders({{"Origin", origin}});
        socket.setUrl("ws://127.0.0.1:" + std::to_string(port) + "/?token=" + token);
        socket.disableAutomaticReconnection();
        socket.setOnMessageCallback([this](const ix::WebSocketMessagePtr& message) {
            if (message->type == ix::WebSocketMessageType::Open) open = true;
            if (message->type == ix::WebSocketMessageType::Close) closed = true;
            if (message->type == ix::WebSocketMessageType::Message) {
                std::lock_guard lock(mutex);
                if (message->binary)
                    binaries.push_back(message->str);
                else
                    messages.push_back(message->str);
            }
        });
        socket.start();
    }

    std::vector<nlohmann::json> takeJson() {
        std::vector<std::string> copy;
        {
            std::lock_guard lock(mutex);
            copy.swap(messages);
        }
        std::vector<nlohmann::json> result;
        for (const auto& text : copy) result.push_back(nlohmann::json::parse(text));
        return result;
    }

    std::vector<std::string> takeBinary() {
        std::vector<std::string> copy;
        {
            std::lock_guard lock(mutex);
            copy.swap(binaries);
        }
        return copy;
    }
};

struct MockTerminalStream final : TerminalStreamAPI {
    std::string written;
    std::vector<std::string> chunks;
    std::string storedSnapshot = "init:";
    uint32_t lastCols = 0;
    uint32_t lastRows = 0;
    bool isClosed = false;
    int code = 0;
    int* destroyCount = nullptr;

    ~MockTerminalStream() override {
        if (destroyCount) ++(*destroyCount);
    }

    void write(std::string_view data) override { written.append(data); }
    void resize(uint32_t cols, uint32_t rows) override {
        lastCols = cols;
        lastRows = rows;
    }
    std::string read() override {
        if (chunks.empty()) return {};
        auto next = std::move(chunks.front());
        chunks.erase(chunks.begin());
        storedSnapshot += next;
        return next;
    }
    std::string snapshot() const override { return storedSnapshot; }
    bool closed() const override { return isClosed; }
    int exitCode() const override { return code; }
};

auto composeTestPanel(NodeBuild& node) {
    auto panel = node.construct<Panel>();
    panel.param("kind", &Panel::kind);
    return panel;
}
auto composeTestGroup(NodeBuild& node) {
    auto group = node.construct<Group>();
    group.param("active", &Group::active);
    group.param("left", &Group::left);
    group.param("top", &Group::top);
    group.param("right", &Group::right);
    group.param("bottom", &Group::bottom);
    group.param("tabs", &Group::tabs);
    group.param("edge", &Group::edge);
    group.param("collapsed", &Group::collapsed);
    return group;
}
auto composeTestWindow(NodeBuild& node) {
    auto win = node.construct<Window>();
    win.param("position", &Window::position);
    win.param("size", &Window::size);
    win.param("state", &Window::state);
    win.param("reference", &Window::reference);
    return win;
}
auto composeTestStream(NodeBuild& node) { return node.construct<MockTerminalStream, TerminalStreamAPI>(); }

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

// A table node in the inspector: its columns with the node, a window of rows as values, a cell written in the form the
// cell has now; a refused value comes back as a failure and leaves the cell.
TEST(Wgui_InspectorReadsAndWritesTableCells, Lattice::Fixture) {
    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    Lattice::NodeId tableId = Lattice::InvalidNodeId;
    {
        ::NodeBuild root{rootId, runtime.nodes};
        auto table = root.emplace<Lattice::BasicTable, Lattice::Table>("kinds");
        table->addColumn<std::string>("name");
        table->addColumn<float>("radius");
        table->addColumn<glm::vec3>("offset");
        table->addRows(2);
        Lattice::exportTable(table);
        tableId = table.id();
    }
    Wgui::Inspector inspector(ExportsView(runtime.nodes), Lattice::TreeView(runtime.nodes),
                              Lattice::StatusView(runtime.nodes), rootId);

    const auto node = inspector.node(tableId);
    REQUIRE(node.contains("table"));
    CHECK(node.at("table").at("columns").size() == 3);
    CHECK(node.at("table").at("actions").size() == 4);

    inspector.setCell(tableId, 1, "radius", 2);
    inspector.setCell(tableId, 1, "offset", nlohmann::json::array({1, 2, 3}));
    inspector.setCell(tableId, 0, "name", "C");
    bool refused = false;
    try {
        inspector.setCell(tableId, 1, "radius", "wide");
    } catch (const Wgui::Failure&) { refused = true; }
    CHECK(refused);

    const auto window = inspector.rows(tableId, 0, 10);
    CHECK(window.at("total") == 2);
    CHECK(window.at("types") == nlohmann::json::array({"string", "float", "vec3"}));
    CHECK(window.at("rows")[0][0] == "C");
    CHECK(window.at("rows")[1][1] == 2.0);
    CHECK(window.at("rows")[1][2] == nlohmann::json::array({1.0, 2.0, 3.0}));
    runtime.nodes.ops.destroyBranch(rootId);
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

TEST(Wgui_BridgeStreamsTerminalBytesAndKeepsNodeUntilPanelRemoved, Lattice::Fixture) {
    Lattice::Context runtime;
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Panel, composeTestPanel>("Panel"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Group, composeTestGroup>("Group"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Window, composeTestWindow>("Window"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<TerminalStreamAPI, composeTestStream>("Mock"),
                                               "Test");

    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Wgui");
    ActionRouter router(ExportsView(runtime.nodes), rootId);
    Wgui::PageInput input;
    Wgui::Bridge bridge(runtime.nodes, rootId, router, input);

    const std::string url = bridge.url();
    const uint16_t port = static_cast<uint16_t>(std::stoul(url.substr(url.rfind(':') + 1)));
    Peer peer(port, bridge.token());
    REQUIRE(eventually([&] {
        bridge.tick();
        return peer.open.load();
    }));

    const auto sendReq = [&](nlohmann::json msg) { peer.socket.sendText(msg.dump()); };
    const auto waitReply = [&](int reqId) {
        nlohmann::json found;
        REQUIRE(eventually([&] {
            bridge.tick();
            for (const auto& msg : peer.takeJson()) {
                if (msg.contains("req") && msg["req"] == reqId) {
                    found = msg;
                    return true;
                }
            }
            return false;
        }));
        return found;
    };

    sendReq({{"req", 1}, {"op", "hello"}, {"protocol", 2}});
    REQUIRE(waitReply(1).at("ok") == true);

    sendReq({{"req", 2},
             {"op", "addPanel"},
             {"name", "term-1"},
             {"kind", "terminal"},
             {"group", "activity"},
             {"window", "main"}});
    REQUIRE(waitReply(2).at("ok") == true);

    sendReq(
        {{"req", 3}, {"op", "streamOpen"}, {"panel", "term-1"}, {"source", "Test::Mock"}, {"cols", 90}, {"rows", 28}});
    const auto openReply = waitReply(3);
    REQUIRE(openReply.at("ok") == true);
    const uint32_t streamId = openReply.at("result").at("stream");
    CHECK(openReply.at("result").at("snapshot") == "aW5pdDo="); // base64("init:")

    const auto panelId = runtime.nodes.registry.find(
        "term-1",
        runtime.nodes.registry.find("activity",
                                    runtime.nodes.registry.find("main", rootId, runtime.nodes.blueprints.id<Window>()),
                                    runtime.nodes.blueprints.id<Group>()),
        runtime.nodes.blueprints.id<Panel>());
    REQUIRE(panelId != Lattice::InvalidNodeId);
    const auto streamNodeId =
        runtime.nodes.registry.find("terminal-term-1", panelId, runtime.nodes.blueprints.find<TerminalStreamAPI>());
    REQUIRE(streamNodeId != Lattice::InvalidNodeId);
    auto* mock = static_cast<MockTerminalStream*>(
        runtime.nodes.factory.resolve(streamNodeId, runtime.nodes.blueprints.find<TerminalStreamAPI>()));
    REQUIRE(mock != nullptr);
    int destroyed = 0;
    mock->destroyCount = &destroyed;
    CHECK(mock->lastCols == 90);
    CHECK(mock->lastRows == 28);

    sendReq({{"req", 4}, {"op", "streamWrite"}, {"panel", "term-1"}, {"data", "aGVsbG8K"}}); // base64("hello\n")
    REQUIRE(waitReply(4).at("ok") == true);
    CHECK(mock->written == "hello\n");

    sendReq({{"req", 5}, {"op", "streamResize"}, {"panel", "term-1"}, {"cols", 120}, {"rows", 40}});
    REQUIRE(waitReply(5).at("ok") == true);
    CHECK(mock->lastCols == 120);
    CHECK(mock->lastRows == 40);

    // Split a 3-byte UTF-8 sequence ("❯" = E2 9D AF) across two reads to verify binary-safe base64 framing.
    mock->chunks.push_back(std::string("\xE2\x9D", 2));
    mock->chunks.push_back(std::string("\xAF!", 2));

    std::string receivedBase64;
    bool gotClosed = false;
    int closedCode = -1;
    mock->isClosed = true;
    mock->code = 42;

    REQUIRE(eventually([&] {
        bridge.tick();
        for (const auto& msg : peer.takeJson()) {
            if (msg.value("event", "") == "streamData" && msg.value("stream", 0u) == streamId)
                receivedBase64 += msg.at("data").get<std::string>();
            if (msg.value("event", "") == "streamClosed" && msg.value("stream", 0u) == streamId) {
                gotClosed = true;
                closedCode = msg.at("exitCode").get<int>();
            }
        }
        return !receivedBase64.empty() && gotClosed;
    }));
    // First tick reads first chunk ("\xE2\x9D" -> "4p0="), second tick reads second chunk ("\xAF!" -> "ryE=").
    REQUIRE(eventually([&] {
        bridge.tick();
        for (const auto& msg : peer.takeJson()) {
            if (msg.value("event", "") == "streamData" && msg.value("stream", 0u) == streamId)
                receivedBase64 += msg.at("data").get<std::string>();
        }
        return receivedBase64 == "4p0=ryE=";
    }));
    CHECK(closedCode == 42);

    // streamClose keeps the child node alive (so popout move preserves PTY); removePanel destroys it.
    sendReq({{"req", 6}, {"op", "streamClose"}, {"panel", "term-1"}});
    REQUIRE(waitReply(6).at("ok") == true);
    runtime.nodes.ops.maintain();
    CHECK(destroyed == 0);

    sendReq({{"req", 7}, {"op", "removePanel"}, {"name", "term-1"}});
    REQUIRE(waitReply(7).at("ok") == true);
    runtime.nodes.ops.maintain();
    CHECK(destroyed == 1);

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Wgui_data_stream_binary_table, Lattice::Fixture) {
    struct LiveTable final : Lattice::Table {
        std::vector<float> values{1.0f, 2.0f, 3.0f, 4.0f};
        uint64_t version = 1;
        Lattice::TableType colType = Lattice::tableType<float>();

        size_t rows() const noexcept override { return values.size(); }
        size_t columns() const noexcept override { return 1; }
        Lattice::ColumnView column(size_t index) const override {
            if (index != 0) throw Lattice::Exception<Lattice::Table>("bad column");
            return {"x", colType, values.data(), values.size(), false};
        }
        void resize(size_t n) override {
            values.resize(n);
            ++version;
        }
        bool readBinaryWindow(size_t first, size_t count, std::vector<std::byte>& out, uint64_t& stamp) const override {
            const size_t begin = std::min(first, values.size());
            const size_t n = std::min(count, values.size() - begin);
            const uint64_t next = (version << 32) ^ (uint64_t(begin) << 16) ^ uint64_t(n);
            if (stamp != 0 && stamp == next) {
                out.clear();
                return true;
            }
            stamp = next;
            const size_t headerBytes = 24;
            const size_t payloadBytes = ((n * sizeof(float)) + 7) & ~size_t{7};
            out.assign(headerBytes + payloadBytes, std::byte{0});
            const uint32_t words[4]{static_cast<uint32_t>(values.size()), static_cast<uint32_t>(begin),
                                    static_cast<uint32_t>(n), 1u};
            std::memcpy(out.data(), words, sizeof(words));
            out[16] = static_cast<std::byte>(Lattice::BinaryColumnType::F32);
            if (n > 0) std::memcpy(out.data() + headerBytes, values.data() + begin, n * sizeof(float));
            return true;
        }

    protected:
        void* mutableElement(size_t /*col*/, size_t row) override { return &values.at(row); }
    };

    Lattice::Context runtime;
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Panel, composeTestPanel>("Panel"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Group, composeTestGroup>("Group"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Window, composeTestWindow>("Window"), "Wgui");
    const auto dataRoot = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Data");
    Lattice::NodeId tableNode = Lattice::InvalidNodeId;
    LiveTable* liveTable = nullptr;
    {
        ::NodeBuild parent{dataRoot, runtime.nodes};
        auto node = parent.emplace<LiveTable, Lattice::Table>("live");
        liveTable = node.operator->();
        Lattice::exportTable(node);
        tableNode = node.id();
    }

    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Wgui");
    ActionRouter router(ExportsView(runtime.nodes), rootId);
    Wgui::PageInput input;
    Wgui::Bridge bridge(runtime.nodes, rootId, router, input);

    const std::string url = bridge.url();
    const uint16_t port = static_cast<uint16_t>(std::stoul(url.substr(url.rfind(':') + 1)));
    Peer peer(port, bridge.token());
    REQUIRE(eventually([&] {
        bridge.tick();
        return peer.open.load();
    }));

    const auto sendReq = [&](nlohmann::json msg) { peer.socket.sendText(msg.dump()); };
    const auto waitReply = [&](int reqId) {
        nlohmann::json found;
        REQUIRE(eventually([&] {
            bridge.tick();
            for (const auto& msg : peer.takeJson()) {
                if (msg.contains("req") && msg["req"] == reqId) {
                    found = msg;
                    return true;
                }
            }
            return false;
        }));
        return found;
    };

    sendReq({{"req", 1}, {"op", "hello"}, {"protocol", 2}});
    REQUIRE(waitReply(1).at("ok") == true);

    sendReq(
        {{"req", 2}, {"op", "dataOpen"}, {"node", tableNode}, {"params", {{"first", 1}, {"count", 2}}}, {"hz", 60}});
    const auto openReply = waitReply(2);
    REQUIRE(openReply.at("ok") == true);
    REQUIRE(openReply.at("result").at("supported") == true);
    const uint32_t streamId = openReply.at("result").at("stream");
    REQUIRE(streamId > 0);
    CHECK(bridge.period() <= std::chrono::milliseconds(17));

    // Initial binary packet arrives on frame().
    std::vector<std::string> packets;
    REQUIRE(eventually([&] {
        bridge.tick();
        bridge.frame();
        auto next = peer.takeBinary();
        packets.insert(packets.end(), next.begin(), next.end());
        return !packets.empty();
    }));
    REQUIRE(packets.size() == 1);
    {
        const auto& pkt = packets[0];
        REQUIRE(pkt.size() >= 24 + 24 + 8);
        uint32_t hdr[4]{};
        std::memcpy(hdr, pkt.data(), sizeof(hdr));
        CHECK((hdr[0] == streamId && hdr[3] == 1u));
        uint64_t seq = 0;
        std::memcpy(&seq, pkt.data() + 16, sizeof(seq));
        CHECK(seq == 1u);
        float f0 = 0, f1 = 0;
        std::memcpy(&f0, pkt.data() + 48, 4);
        std::memcpy(&f1, pkt.data() + 52, 4);
        CHECK((f0 == 2.0f && f1 == 3.0f));
    }

    // Unchanged stamp emits no duplicate packet.
    std::this_thread::sleep_for(25ms);
    bridge.tick();
    bridge.frame();
    CHECK(peer.takeBinary().empty());

    // Ack + mutate sends updated payload.
    sendReq({{"req", 3}, {"op", "dataAck"}, {"stream", streamId}});
    REQUIRE(waitReply(3).at("ok") == true);
    liveTable->values[2] = 99.5f;
    ++liveTable->version;
    packets.clear();
    REQUIRE(eventually([&] {
        bridge.tick();
        bridge.frame();
        auto next = peer.takeBinary();
        packets.insert(packets.end(), next.begin(), next.end());
        return !packets.empty();
    }));
    float updated = 0;
    std::memcpy(&updated, packets[0].data() + 52, 4);
    CHECK(updated == 99.5f);

    // Reconfigure window forces fresh frame for the new window.
    sendReq({{"req", 4}, {"op", "dataAck"}, {"stream", streamId}});
    REQUIRE(waitReply(4).at("ok") == true);
    sendReq({{"req", 5}, {"op", "dataConfigure"}, {"stream", streamId}, {"params", {{"first", 3}, {"count", 1}}}});
    REQUIRE(waitReply(5).at("ok") == true);
    packets.clear();
    REQUIRE(eventually([&] {
        bridge.tick();
        bridge.frame();
        auto next = peer.takeBinary();
        packets.insert(packets.end(), next.begin(), next.end());
        return !packets.empty();
    }));
    float row3 = 0;
    std::memcpy(&row3, packets[0].data() + 48, 4);
    CHECK(row3 == 4.0f);

    sendReq({{"req", 6}, {"op", "dataClose"}, {"stream", streamId}});
    REQUIRE(waitReply(6).at("ok") == true);

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
    runtime.nodes.ops.destroyBranch(dataRoot);
}
