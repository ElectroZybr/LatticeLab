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
#include <fstream>
#include <json/ValueJson.hpp>
#include <stdio/IOSubsystem.hpp>
#include <lattice-tools/BasicTable.hpp>
#include <stdio/JsonParser.hpp>
#include <stdio/TomlParser.hpp>
#include <stdio/YamlParser.hpp>
#include <wgui/BarCatalog.hpp>
#include <wgui/Bridge.hpp>
#include <wgui/IconCatalog.hpp>
#include <wgui/Inspector.hpp>
#include <wgui/Json.hpp>
#include <wgui/PageInput.hpp>
#include <wgui/Panel.hpp>
#include <wgui/PanelView.hpp>
#include <wgui/TerminalStream.hpp>
#include <wgui/FloatingView.hpp>
#include <wgui/TitleBarWidget.hpp>
#include <wgui/Transport.hpp>

using namespace std::chrono_literals;

namespace {

Wgui::Runtime makeWguiRuntime(Lattice::NodeSystem& nodes, Lattice::NodeId root) {
    return Wgui::Runtime{Lattice::TreeView{nodes}, Lattice::ExportsView{nodes}, Lattice::StatusView{nodes},
                         Lattice::TreeControl{nodes, root}, Lattice::MutationsView{nodes.mutations}};
}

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

auto composeTestPanel(Lattice::NodeBuild& node) {
    auto panel = node.construct<Panel>();
    panel.param("kind", &Panel::kind);
    return panel;
}
auto composeTestGroup(Lattice::NodeBuild& node) {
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
auto composeTestWindow(Lattice::NodeBuild& node) {
    auto win = node.construct<Window>();
    win.param("position", &Window::position);
    win.param("size", &Window::size);
    win.param("state", &Window::state);
    return win;
}
auto composeTestStream(Lattice::NodeBuild& node) { return node.construct<MockTerminalStream, TerminalStreamAPI>(); }

}

TEST(Wgui_ValueRoundTrip, Lattice::Fixture) {
    const Lattice::Value vector{glm::vec3(1.f, 2.f, 3.f)};
    const auto restored = Wgui::fromJson(Json::toJson(vector), vector);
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
    Lattice::NodeId tableNodeId = Lattice::InvalidNodeId;
    Lattice::ExportId tableId = Lattice::InvalidExportId;
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto table = root.emplace<Lattice::BasicTable>("kinds");
        table.ref()->addColumn<std::string>("name");
        table.ref()->addColumn<float>("radius");
        table.ref()->addColumn<glm::vec3>("offset");
        table.ref()->addRows(2);
        tableId = table.table("rows");
        tableNodeId = table.id();
    }
    Wgui::Inspector inspector(Lattice::ExportsView(runtime.nodes), Lattice::TreeView(runtime.nodes),
                              Lattice::StatusView(runtime.nodes), rootId);

    const auto node = Json::toJson(inspector.node(tableNodeId));
    REQUIRE(node.contains("tables") && node.at("tables").size() == 1);
    const auto& tbl = node.at("tables")[0];
    CHECK(tbl.at("id").get<Lattice::ExportId>() == tableId);
    CHECK(tbl.at("name").get<std::string>() == "rows");
    CHECK(tbl.at("columns").size() == 3);
    CHECK(tbl.at("columns")[0].at("editable").get<bool>());
    CHECK(tbl.at("canAddRow").get<bool>());

    inspector.setCell(tableId, 1, "radius", Lattice::Value{int64_t{2}});
    inspector.setCell(tableId, 1, "offset", Lattice::Value{Lattice::Array{int64_t{1}, int64_t{2}, int64_t{3}}});
    inspector.setCell(tableId, 0, "name", Lattice::Value{std::string{"C"}});
    bool refused = false;
    try {
        inspector.setCell(tableId, 1, "radius", Lattice::Value{std::string{"wide"}});
    } catch (const Wgui::Failure&) { refused = true; }
    CHECK(refused);

    const auto window = Json::toJson(inspector.rows(tableId, 0, 10));
    CHECK(window.at("total") == 2);
    CHECK(window.at("types") == nlohmann::json::array({"string", "float", "vec3"}));
    CHECK(window.at("rows")[0][0] == "C");
    CHECK(window.at("rows")[1][1] == 2.0);
    CHECK(window.at("rows")[1][2] == nlohmann::json::array({1.0, 2.0, 3.0}));
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Wgui_InspectorHidesAddRowAndLockForReadOnlyTable, Lattice::Fixture) {
    struct ReadOnlyTable final : Lattice::Table {
        std::vector<int64_t> values{10, 20};
        Lattice::TableType colType = Lattice::tableType<int64_t>();
        size_t rows() const noexcept override { return values.size(); }
        size_t columns() const noexcept override { return 1; }
        Lattice::ColumnView column(size_t index) const override {
            if (index != 0) throw Lattice::Exception<Lattice::Table>("bad column");
            return {"id", colType, values.data(), values.size(), sizeof(int64_t)};
        }
        void resize(size_t) override { throw Lattice::Exception<Lattice::Table>("read-only"); }
        bool columnEditable(size_t) const override { return false; }

    protected:
        void writeElement(size_t, size_t, const void*) override {
            throw Lattice::Exception<Lattice::Table>("read-only");
        }
    };

    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    Lattice::NodeId tableId = Lattice::InvalidNodeId;
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto table = root.emplace<ReadOnlyTable>("readonly");
        table.table("rows");
        tableId = table.id();
    }
    Wgui::Inspector inspector(Lattice::ExportsView(runtime.nodes), Lattice::TreeView(runtime.nodes),
                              Lattice::StatusView(runtime.nodes), rootId);

    const auto node = Json::toJson(inspector.node(tableId));
    REQUIRE(node.contains("tables") && node.at("tables").size() == 1);
    const auto& tbl = node.at("tables")[0];
    CHECK(tbl.at("columns").size() == 1);
    CHECK(!tbl.at("columns")[0].at("editable").get<bool>());
    CHECK(!tbl.at("canAddRow").get<bool>());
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
    ActionRouter router(Lattice::ExportsView(runtime.nodes), rootId);
    Wgui::PageInput input;
    Wgui::Bridge bridge(makeWguiRuntime(runtime.nodes, rootId), rootId, router, input);
    const auto addPanelId = runtime.nodes.exports.action<std::string, std::string, std::string, std::string>(
        rootId, "add_panel",
        [&bridge](Lattice::ActionContext&, const std::string& name, const std::string& kind, const std::string& group,
                  const std::string& window) { bridge.addPanel(name, kind, group, window); },
        {"name", "kind", "group", "window"});
    const auto removePanelId = runtime.nodes.exports.action<std::string>(
        rootId, "remove_panel",
        [&bridge](Lattice::ActionContext&, const std::string& name) { bridge.removePanel(name); }, {"name"});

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
             {"op", "invoke"},
             {"id", addPanelId},
             {"args", nlohmann::json::array({"term-1", "terminal", "activity", "main"})}});
    REQUIRE(waitReply(2).at("ok") == true);

    sendReq({{"req", 3},
             {"op", "channelOpen"},
             {"kind", "terminal"},
             {"panel", "term-1"},
             {"source", "Test::Mock"},
             {"cols", 90},
             {"rows", 28}});
    const auto openReply = waitReply(3);
    REQUIRE(openReply.at("ok") == true);
    const uint32_t streamId = openReply.at("result").at("channel");

    // Snapshot ("init:") arrives on the same or next tick as binary packet kind = 2, b = 1.
    std::string initBytes;
    REQUIRE(eventually([&] {
        bridge.tick();
        for (const auto& pkt : peer.takeBinary()) {
            if (pkt.size() < 24) continue;
            uint32_t hdr[4]{};
            std::memcpy(hdr, pkt.data(), sizeof(hdr));
            if (hdr[0] == streamId && hdr[3] == 2u) initBytes.append(pkt.data() + 24, pkt.size() - 24);
        }
        return !initBytes.empty();
    }));
    CHECK(initBytes == "init:");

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

    std::string inputFrame(4 + 6, '\0');
    std::memcpy(inputFrame.data(), &streamId, sizeof(streamId));
    std::memcpy(inputFrame.data() + 4, "hello\n", 6);
    peer.socket.sendBinary(inputFrame);
    REQUIRE(eventually([&] {
        bridge.tick();
        return mock->written == "hello\n";
    }));

    sendReq({{"req", 5}, {"op", "channelSend"}, {"channel", streamId}, {"cols", 120}, {"rows", 40}});
    REQUIRE(waitReply(5).at("ok") == true);
    CHECK(mock->lastCols == 120);
    CHECK(mock->lastRows == 40);

    // Split a 3-byte UTF-8 sequence ("❯" = E2 9D AF) across two reads to verify raw binary framing.
    mock->chunks.push_back(std::string("\xE2\x9D", 2));
    mock->chunks.push_back(std::string("\xAF!", 2));

    std::string receivedBytes;
    bool gotClosed = false;
    int closedCode = -1;
    mock->isClosed = true;
    mock->code = 42;

    REQUIRE(eventually([&] {
        bridge.tick();
        for (const auto& msg : peer.takeJson()) {
            if (msg.value("event", "") == "channelMeta" && msg.value("channel", 0u) == streamId &&
                msg.value("closed", false)) {
                gotClosed = true;
                closedCode = msg.at("exitCode").get<int>();
            }
        }
        for (const auto& pkt : peer.takeBinary()) {
            if (pkt.size() < 24) continue;
            uint32_t hdr[4]{};
            std::memcpy(hdr, pkt.data(), sizeof(hdr));
            if (hdr[0] == streamId && hdr[3] == 2u) receivedBytes.append(pkt.data() + 24, pkt.size() - 24);
        }
        return receivedBytes == "\xE2\x9D\xAF!" && gotClosed;
    }));
    CHECK(closedCode == 42);

    // channelClose keeps the child node alive (so popout move preserves PTY); removePanel destroys it.
    sendReq({{"req", 6}, {"op", "channelClose"}, {"channel", streamId}});
    REQUIRE(waitReply(6).at("ok") == true);
    runtime.nodes.ops.maintain();
    CHECK(destroyed == 0);

    sendReq({{"req", 7}, {"op", "invoke"}, {"id", removePanelId}, {"args", nlohmann::json::array({"term-1"})}});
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
            return {"x", colType, values.data(), values.size(), sizeof(float)};
        }
        void resize(size_t n) override {
            values.resize(n);
            ++version;
        }
        bool readBinaryWindow(Lattice::TableWindow win, std::vector<std::byte>& out, uint64_t& stamp) const override {
            const size_t begin = std::min(win.firstRow, values.size());
            const size_t n = std::min(win.rowCount, values.size() - begin);
            const uint64_t next = (version << 32) ^ (uint64_t(begin) << 16) ^ uint64_t(n);
            if (stamp != 0 && stamp == next) {
                out.clear();
                return true;
            }
            stamp = next;
            const Lattice::BinaryColumnType types[1]{Lattice::BinaryColumnType::F32};
            Lattice::BinaryTableWriter writer(out);
            writer.begin(values.size(), begin, n, 1, 0, types);
            writer.writeColumn(column(0), begin, n);
            return true;
        }

    protected:
        void writeElement(size_t /*col*/, size_t row, const void* value) override {
            std::memcpy(&values.at(row), value, sizeof(float));
        }
    };

    Lattice::Context runtime;
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Panel, composeTestPanel>("Panel"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Group, composeTestGroup>("Group"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Window, composeTestWindow>("Window"), "Wgui");
    const auto dataRoot = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Data");
    Lattice::ExportId tableId = Lattice::InvalidExportId;
    LiveTable* liveTable = nullptr;
    {
        Lattice::NodeBuild parent{dataRoot, runtime.nodes};
        auto node = parent.emplace<LiveTable>("live");
        liveTable = node.ref().get();
        tableId = node.table("samples");
    }

    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Wgui");
    ActionRouter router(Lattice::ExportsView(runtime.nodes), rootId);
    Wgui::PageInput input;
    Wgui::Bridge bridge(makeWguiRuntime(runtime.nodes, rootId), rootId, router, input);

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
             {"op", "channelOpen"},
             {"kind", "data"},
             {"table", tableId},
             {"params", {{"first", 1}, {"count", 2}}},
             {"hz", 60}});
    const auto openReply = waitReply(2);
    REQUIRE(openReply.at("ok") == true);
    REQUIRE(openReply.at("result").at("supported") == true);
    const uint32_t streamId = openReply.at("result").at("channel");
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
        REQUIRE(pkt.size() >= 24 + 32 + 8);
        uint32_t hdr[4]{};
        std::memcpy(hdr, pkt.data(), sizeof(hdr));
        CHECK((hdr[0] == streamId && hdr[3] == 1u));
        uint64_t seq = 0;
        std::memcpy(&seq, pkt.data() + 16, sizeof(seq));
        CHECK(seq == 1u);
        float f0 = 0, f1 = 0;
        std::memcpy(&f0, pkt.data() + 56, 4);
        std::memcpy(&f1, pkt.data() + 60, 4);
        CHECK((f0 == 2.0f && f1 == 3.0f));
    }

    // Unchanged stamp emits no duplicate packet.
    std::this_thread::sleep_for(25ms);
    bridge.tick();
    bridge.frame();
    CHECK(peer.takeBinary().empty());

    // Ack + mutate sends updated payload.
    sendReq({{"req", 3}, {"op", "channelAck"}, {"channel", streamId}});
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
    std::memcpy(&updated, packets[0].data() + 60, 4);
    CHECK(updated == 99.5f);

    // Reconfigure window forces fresh frame for the new window.
    sendReq({{"req", 4}, {"op", "channelAck"}, {"channel", streamId}});
    REQUIRE(waitReply(4).at("ok") == true);
    sendReq({{"req", 5}, {"op", "channelSend"}, {"channel", streamId}, {"params", {{"first", 3}, {"count", 1}}}});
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
    std::memcpy(&row3, packets[0].data() + 56, 4);
    CHECK(row3 == 4.0f);

    sendReq({{"req", 6}, {"op", "channelClose"}, {"channel", streamId}});
    REQUIRE(waitReply(6).at("ok") == true);

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
    runtime.nodes.ops.destroyBranch(dataRoot);
}

namespace {
struct PanelCatalog {};

auto composeTestPanelCatalog(Lattice::NodeBuild& node) { return node.construct<PanelCatalog>(); }
auto composeTestPanelView(Lattice::NodeBuild& node) {
    auto view = node.construct<PanelView>(PanelView{"packages/test/web", "terminal"});
    view.param("web", &PanelView::web);
    view.param("kind", &PanelView::kind);
    return view;
}
auto composeTestTitleBarWidget(Lattice::NodeBuild& node) {
    auto widget = node.construct<TitleBarWidget>(TitleBarWidget{"packages/test/web", "mock-widget"});
    widget.param("web", &TitleBarWidget::web);
    widget.param("kind", &TitleBarWidget::kind);
    return widget;
}
auto composeTestFloatingView(Lattice::NodeBuild& node) {
    auto view = node.construct<FloatingView>(FloatingView{"packages/test/web", "mock-floating"});
    view.param("web", &FloatingView::web);
    view.param("kind", &FloatingView::kind);
    return view;
}

struct BarTempDir {
    std::filesystem::path root;

    explicit BarTempDir(std::string_view tag) {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() / ("wgui-bars-" + std::string(tag) + "-" + std::to_string(stamp));
        std::filesystem::create_directories(root);
    }

    ~BarTempDir() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    std::filesystem::path write(const std::filesystem::path& relative, std::string_view content) const {
        const auto path = root / relative;
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << content;
        return path;
    }
};

struct BarTestIO {
    TomlParser toml;
    YamlParser yaml;
    JsonParser json;
    IOSubsystem io{{&toml, &yaml, &json}};
};
}

TEST(Wgui_BarCatalogLayersItemsAndPolling, Lattice::Fixture) {
    Lattice::Context runtime;
    runtime.nodes.blueprints.addImplementation(
        Lattice::implementation<PanelCatalog, composeTestPanelCatalog>("PanelCatalog"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<PanelView, composeTestPanelView>("Terminal"),
                                               "Test");
    runtime.nodes.blueprints.addImplementation(
        Lattice::implementation<TitleBarWidget, composeTestTitleBarWidget>("MockWidget"), "Mock");
    runtime.nodes.blueprints.addImplementation(
        Lattice::implementation<FloatingView, composeTestFloatingView>("MockFloating"), "Mock");

    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    const auto wguiId = runtime.nodes.factory.folder(rootId, "Wgui");
    const auto targetId = runtime.nodes.factory.folder(rootId, "Target");
    const auto catalogId =
        runtime.nodes.builder.add(wguiId, runtime.nodes.blueprints.resolve("Wgui::PanelCatalog"), "catalog");
    const auto widgetId =
        runtime.nodes.builder.add(catalogId, runtime.nodes.blueprints.resolve("Mock::MockWidget"), "Mock::MockWidget");

    std::string mode = "a";
    bool flagA = true;
    bool flagB = false;
    bool choiceFlag = true;
    int64_t count = 1;
    {
        Lattice::NodeBuild wguiBuild{wguiId, runtime.nodes};
        wguiBuild.action("run", [](Lattice::ActionContext&, const std::string&) {}, {"arg"});
        wguiBuild.action("show_panel",
                         [](Lattice::ActionContext&, const std::string&, const std::string&, const std::string&) {},
                         {"kind", "group", "window"});
        wguiBuild.action("open_panel",
                         [](Lattice::ActionContext&, const std::string&, const std::string&, const std::string&) {},
                         {"kind", "group", "window"});

        Lattice::NodeBuild targetBuild{targetId, runtime.nodes};
        targetBuild.param("mode", mode).choices({"a", "b"});
        targetBuild.param("beta", flagB);
        targetBuild.param("alpha", flagA);
        targetBuild.param("choiceFlag", choiceFlag).choices({true, false});
        targetBuild.param("count", count);
    }

    BarTempDir dir("merge");
    BarTestIO files;

    dir.write("pkg-a/main.toml", R"(
[window.main.file]
kind = "menu"
zone = "left"
order = 1

[window.main.new]
menu = "file"
order = 1
action = "/Wgui/run"
args = ["new"]

[window.main.view]
kind = "menu"
zone = "left"
order = 2

[window.main.palette]
menu = "view/appearance"
order = 1
choice = "/Target/mode"
label = "palette"

[window.main.flag]
menu = "view"
order = 1
toggle = "/Target/alpha"
label = "flag"

[window.main.flags]
menu = "view/extras"
order = 1
toggles = "/Target"
locale = "test"

[window.main.panels]
menu = "view"
order = 2
panels = "workspace"

[window.main.history]
zone = "center"
order = 1
when = "/Target"
enabledBy = "/Target/count"
action = "/Wgui/run"
args = ["undo"]

[window.main.search]
zone = "center"
order = 3
widget = "Mock::MockWidget"

[panel.terminal.new-term]
order = 1
action = "/Wgui/run"
args = ["term"]

[panel.terminal.restart]
order = 3
action = "/Wgui/run"
args = ["restart"]
)");

    dir.write("pkg-b/extra.toml", R"(
[window.main.plugin-export]
menu = "file"
order = 2
action = "/Wgui/run"
args = ["export"]

[panel.terminal.new-cli]
order = 2
when = "/Target"
action = "/Wgui/run"
args = ["$selectedPath"]

[panel.terminal.bad-args]
action = "/Wgui/run"

[panel.terminal.hidden-when]
when = "/MissingNode"
action = "/Wgui/run"
args = ["x"]

[window.default.close]
zone = "right"
order = 2
tone = "danger"
icon = "close"
action = "/Wgui/run"
args = ["close"]

[window.default.min]
zone = "right"
order = 1
icon = "minimize"
action = "/Wgui/run"
args = ["min"]
)");

    const auto userFile = dir.write("user/override.toml", R"(
[window.main.plugin-export]
order = 0

[panel.terminal.restart]
enabled = false
)");

    Wgui::BarCatalog catalog(files.io, {dir.root / "pkg-a", dir.root / "pkg-b", dir.root / "user"});
    const nlohmann::json panelViews = nlohmann::json::array({{{"name", "Test::Terminal"}, {"kind", "terminal"}}});

    const auto mainBar = catalog.project(Lattice::TreeView{runtime.nodes}, Lattice::ExportsView{runtime.nodes}, wguiId,
                                         "window", "main", panelViews);
    REQUIRE(mainBar.is_object());
    const auto& left = mainBar.at("zones").at("left");
    REQUIRE(left.size() == 2);
    CHECK(left[0].at("fallback") == "file");
    REQUIRE(left[0].at("items").size() == 2);
    CHECK(left[0].at("items")[0].at("fallback") == "plugin-export");
    CHECK(left[0].at("items")[1].at("fallback") == "new");

    CHECK(left[1].at("fallback") == "view");
    const auto& viewItems = left[1].at("items");
    REQUIRE(viewItems.size() == 4);
    CHECK(viewItems[0].at("fallback") == "appearance");
    CHECK(viewItems[0].at("items")[0].at("kind") == "choice");
    CHECK(viewItems[1].at("fallback") == "extras");
    REQUIRE(viewItems[1].at("items").size() == 2);
    CHECK(viewItems[1].at("items")[0].at("label") == "alpha");
    CHECK(viewItems[1].at("items")[1].at("label") == "beta");
    CHECK(viewItems[2].at("kind") == "toggle");
    CHECK(viewItems[3].at("submenu") == true);

    const auto& center = mainBar.at("zones").at("center");
    REQUIRE(center.size() == 2);
    CHECK(center[0].at("fallback") == "history");
    CHECK(center[0].contains("enabledBy"));
    CHECK(center[1].at("kind") == "widget");
    CHECK(center[1].at("id") == widgetId);
    CHECK(center[1].at("widgetKind") == "mock-widget");

    const auto defaultWin = catalog.project(Lattice::TreeView{runtime.nodes}, Lattice::ExportsView{runtime.nodes},
                                            wguiId, "window", "default", panelViews);
    REQUIRE(defaultWin.is_object());
    const auto& winRight = defaultWin.at("zones").at("right");
    REQUIRE(winRight.size() == 2);
    CHECK(winRight[0].at("fallback") == "min");
    CHECK(winRight[1].at("fallback") == "close");
    CHECK(winRight[1].at("tone") == "danger");

    auto panelBars = catalog.projectPanels(Lattice::TreeView{runtime.nodes}, Lattice::ExportsView{runtime.nodes},
                                           wguiId, panelViews);
    REQUIRE(panelBars.contains("terminal"));
    auto termRight = panelBars.at("terminal").at("zones").at("right");
    REQUIRE(termRight.size() == 2);
    CHECK(termRight[0].at("fallback") == "new-term");
    CHECK(termRight[1].at("fallback") == "new-cli");
    CHECK(termRight[1].at("args") == nlohmann::json::array({"$selectedPath"}));

    // Editing the user override file must be detected by poll().
    dir.write("user/override.toml", R"(
[window.main.plugin-export]
order = 0

[panel.terminal.restart]
enabled = true
)");
    REQUIRE(catalog.poll());
    panelBars = catalog.projectPanels(Lattice::TreeView{runtime.nodes}, Lattice::ExportsView{runtime.nodes}, wguiId,
                                      panelViews);
    termRight = panelBars.at("terminal").at("zones").at("right");
    REQUIRE(termRight.size() == 3);
    CHECK(termRight[2].at("fallback") == "restart");

    // Typed named children resolve by short name when unique and reject ambiguity.
    struct NamedChildA { int a = 1; };
    struct NamedChildB { int b = 2; };
    const auto styleId = Lattice::NodeBuild{targetId, runtime.nodes}.emplace<NamedChildA>("style").id();
    const auto dup1 = Lattice::NodeBuild{targetId, runtime.nodes}.emplace<NamedChildA>("shared").id();
    const auto dup2 = Lattice::NodeBuild{targetId, runtime.nodes}.emplace<NamedChildB>("shared").id();
    (void)dup1;
    (void)dup2;
    const Lattice::TreeView treeView{runtime.nodes};
    CHECK(Wgui::BarCatalog::resolveNodePath(treeView, wguiId, "/Target/style") == styleId);
    CHECK(Wgui::BarCatalog::resolveNodePath(treeView, wguiId, "/Target/NamedChildA:shared") == dup1);
    CHECK(Wgui::BarCatalog::resolveNodePath(treeView, wguiId, "/Target/shared") == Lattice::InvalidNodeId);

    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Wgui_BridgeBarCatalogSelectionAndWindowCommand, Lattice::Fixture) {
    Lattice::Context runtime;
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Panel, composeTestPanel>("Panel"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Group, composeTestGroup>("Group"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Window, composeTestWindow>("Window"), "Wgui");
    runtime.nodes.blueprints.addImplementation(
        Lattice::implementation<PanelCatalog, composeTestPanelCatalog>("PanelCatalog"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<PanelView, composeTestPanelView>("Terminal"),
                                               "Test");
    runtime.nodes.blueprints.addImplementation(
        Lattice::implementation<TitleBarWidget, composeTestTitleBarWidget>("MockWidget"), "Mock");
    runtime.nodes.blueprints.addImplementation(
        Lattice::implementation<FloatingView, composeTestFloatingView>("MockFloating"), "Mock");

    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    const auto wguiId = runtime.nodes.factory.folder(rootId, "Wgui");
    const auto targetId = runtime.nodes.factory.folder(rootId, "Target");
    runtime.nodes.builder.add(wguiId, runtime.nodes.blueprints.resolve("Wgui::PanelCatalog"), "catalog");
    runtime.nodes.builder.add(wguiId, runtime.nodes.blueprints.resolve("Wgui::Window"), "main");
    {
        Lattice::NodeBuild wguiBuild{wguiId, runtime.nodes};
        wguiBuild.action("act", [](Lattice::ActionContext&, const std::string&) {}, {"arg"});
    }

    BarTempDir dir("bridge");
    BarTestIO files;
    dir.write("bars/bars.toml", R"(
[window.default.close]
zone = "right"
order = 1
tone = "danger"
icon = "close"
action = "/Wgui/act"
args = ["$window"]

[window.main.search]
zone = "center"
order = 1
widget = "Mock::MockWidget"

[panel.terminal.new-term]
action = "/Wgui/act"
args = ["$selectedPath"]
)");

    ActionRouter router(Lattice::ExportsView(runtime.nodes), wguiId);
    Wgui::PageInput input;
    Wgui::Bridge bridge(makeWguiRuntime(runtime.nodes, wguiId), wguiId, router, input);
    {
        Lattice::NodeBuild wguiBuild{wguiId, runtime.nodes};
        wguiBuild.param("selected", [&] { return bridge.selectedNode(); }).setter([&](int64_t id) {
            return bridge.setSelected(id);
        });
    }
    const auto selectedExport = runtime.nodes.exports.find(wguiId, "selected");
    REQUIRE(selectedExport != Lattice::InvalidExportId);
    bridge.useBars(files.io, {dir.root / "bars"});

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
    const auto hello = waitReply(1);
    REQUIRE(hello.at("ok") == true);
    const auto& snap = hello.at("result").at("snapshot");
    CHECK(snap.at("contextMenus").is_object());
    REQUIRE(snap.at("windowBar").is_object());
    CHECK(snap.at("windowBar").at("zones").at("right").size() == 1);
    CHECK(snap.at("windowBar").at("zones").at("right")[0].at("tone") == "danger");
    REQUIRE(snap.at("panelBars").contains("terminal"));
    CHECK(snap.at("panelBars").at("terminal").at("zones").at("right")[0].at("fallback") == "new-term");
    REQUIRE(snap.at("windows").size() == 1);
    CHECK(snap.at("windows")[0].at("titleBar").at("zones").at("center")[0].at("widgetKind") == "mock-widget");
    REQUIRE(snap.at("floatingViews").size() == 1);
    CHECK(snap.at("floatingViews")[0].at("kind") == "mock-floating");
    CHECK(snap.at("floatingViews")[0].at("web") == "packages/test/web");

    CHECK(!bridge.hasSelected());
    CHECK(bridge.selectedNode() == -1);
    CHECK(bridge.selectedPath().empty());

    sendReq({{"req", 2}, {"op", "set"}, {"id", selectedExport}, {"value", static_cast<int64_t>(targetId)}});
    bool sawReply2 = false;
    bool sawSelection = false;
    bool sawTreeOnSelect = false;
    REQUIRE(eventually([&] {
        bridge.tick();
        for (const auto& msg : peer.takeJson()) {
            if (msg.contains("req") && msg["req"] == 2) {
                CHECK(msg.at("ok") == true);
                sawReply2 = true;
            }
            if (msg.value("event", "") == "selection" && msg.value("selected", int64_t{-1}) == int64_t(targetId) &&
                msg.value("selectedPath", "") == "/Target")
                sawSelection = true;
            if (msg.value("event", "") == "tree") sawTreeOnSelect = true;
        }
        return sawReply2 && sawSelection;
    }));
    CHECK(!sawTreeOnSelect);
    CHECK(bridge.hasSelected());
    CHECK(bridge.selectedNode() == static_cast<int64_t>(targetId));
    CHECK(bridge.selectedPath() == "/Target");

    sendReq({{"req", 20}, {"op", "tree"}});
    const auto treeAfterSelect = waitReply(20);
    REQUIRE(treeAfterSelect.at("ok") == true);
    CHECK(treeAfterSelect.at("result").at("selected") == static_cast<int64_t>(targetId));
    CHECK(treeAfterSelect.at("result").at("selectedPath") == "/Target");

    sendReq({{"req", 3}, {"op", "set"}, {"id", selectedExport}, {"value", -1}});
    REQUIRE(waitReply(3).at("ok") == true);
    CHECK(!bridge.hasSelected());
    CHECK(bridge.selectedNode() == -1);
    CHECK(bridge.selectedPath().empty());

    sendReq({{"req", 4}, {"op", "set"}, {"id", selectedExport}, {"value", 999999}});
    CHECK(waitReply(4).at("ok") == false);

    for (std::string_view cmd : {"minimize", "maximize", "close"}) {
        bridge.windowCommand("main", cmd);
        bool gotEvent = false;
        REQUIRE(eventually([&] {
            bridge.tick();
            for (const auto& msg : peer.takeJson()) {
                if (msg.value("event", "") == "windowCommand" && msg.value("window", "") == "main" &&
                    msg.value("command", "") == cmd) {
                    gotEvent = true;
                    return true;
                }
            }
            return false;
        }));
        CHECK(gotEvent);
    }
    bool unknownThrew = false;
    try {
        bridge.windowCommand("missing-window", "close");
    } catch (const std::invalid_argument&) { unknownThrew = true; }
    CHECK(unknownThrew);

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Wgui_IconCatalogLayersAssetsAndPolling, Lattice::Fixture) {
    BarTempDir dir("icons");

    dir.write("pkg/close.svg", "<svg/>");
    dir.write("pkg/package/alpha.color.svg", "<svg/>");
    dir.write("pkg/assets/banner.png", "png");
    dir.write("pkg/ignore.toml", "unused = true\n");

    dir.write("project/assets/banner.svg", "<svg/>");
    dir.write("user/close.png", "png");
    dir.write("user/badge.webp", "webp");

    Wgui::IconCatalog catalog({dir.root / "pkg", dir.root / "project", dir.root / "user"});
    CHECK(catalog.revision() == 1);
    const auto payload = catalog.payload();
    REQUIRE(payload.at("revision") == 1);
    const auto& icons = payload.at("icons");

    // Higher layer overrides lower layer (.svg -> mask, .color.svg and raster -> image); non-images are ignored.
    CHECK(icons.at("close").at("kind") == "image");
    CHECK(icons.at("close").at("path") == "close.png");
    CHECK(icons.at("assets/banner").at("kind") == "mask");
    CHECK(icons.at("assets/banner").at("path") == "assets/banner.svg");
    CHECK(icons.at("package/alpha").at("kind") == "image");
    CHECK(icons.at("package/alpha").at("path") == "package/alpha.color.svg");
    CHECK(icons.at("badge").at("kind") == "image");
    CHECK(icons.at("badge").at("path") == "badge.webp");
    CHECK(!icons.contains("ignore"));

    // Poll reports no change when untouched, and bumps revision on edit.
    CHECK(!catalog.poll());
    dir.write("user/package/cli.svg", "<svg/>");
    REQUIRE(catalog.poll());
    CHECK(catalog.revision() == 2);
    const auto polledCli = catalog.payload().at("icons").at("package/cli");
    CHECK(polledCli.at("kind") == "mask");
    CHECK(polledCli.at("path") == "package/cli.svg");
}

TEST(Wgui_BridgeIconsRequestAndReload, Lattice::Fixture) {
    Lattice::Context runtime;
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Panel, composeTestPanel>("Panel"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Group, composeTestGroup>("Group"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Window, composeTestWindow>("Window"), "Wgui");
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    const auto wguiId = runtime.nodes.factory.folder(rootId, "Wgui");

    BarTempDir dir("bridge-icons");
    dir.write("icons/package/test.svg", "<svg/>");
    dir.write("icons/brand/logo.png", "png");

    ActionRouter router(Lattice::ExportsView(runtime.nodes), wguiId);
    Wgui::PageInput input;
    Wgui::Bridge bridge(makeWguiRuntime(runtime.nodes, wguiId), wguiId, router, input);
    bridge.useIcons({dir.root / "icons"});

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
    const auto hello = waitReply(1);
    REQUIRE(hello.at("ok") == true);
    const auto& snap = hello.at("result").at("snapshot");
    CHECK(snap.at("iconsRevision") == 1);

    sendReq({{"req", 2}, {"op", "icons"}});
    const auto iconsReply = waitReply(2);
    REQUIRE(iconsReply.at("ok") == true);
    CHECK(iconsReply.at("result").at("revision") == 1);
    const auto& initialIcons = iconsReply.at("result").at("icons");
    CHECK(initialIcons.at("package/test").at("kind") == "mask");
    CHECK(initialIcons.at("package/test").at("path") == "package/test.svg");
    CHECK(initialIcons.at("brand/logo").at("kind") == "image");
    CHECK(initialIcons.at("brand/logo").at("path") == "brand/logo.png");

    dir.write("icons/package/added.color.svg", "<svg/>");
    bridge.reloadIcons();

    sendReq({{"req", 3}, {"op", "icons"}});
    const auto updatedReply = waitReply(3);
    REQUIRE(updatedReply.at("ok") == true);
    CHECK(updatedReply.at("result").at("revision") == 2);
    const auto& addedIcon = updatedReply.at("result").at("icons").at("package/added");
    CHECK(addedIcon.at("kind") == "image");
    CHECK(addedIcon.at("path") == "package/added.color.svg");

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Wgui_BridgeScreenshotRoundTripValidationAndErrors, Lattice::Fixture) {
    Lattice::Context runtime;
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Panel, composeTestPanel>("Panel"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Group, composeTestGroup>("Group"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Window, composeTestWindow>("Window"), "Wgui");
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    const auto wguiId = runtime.nodes.factory.folder(rootId, "Wgui");

    ActionRouter router(Lattice::ExportsView(runtime.nodes), wguiId);
    Wgui::PageInput input;
    Wgui::Bridge bridge(makeWguiRuntime(runtime.nodes, wguiId), wguiId, router, input);

    // Offline & validation rejections.
    for (auto bad : {std::string(""), std::string("/tmp/shot.gif"), std::string("/tmp/noext")}) {
        bool threw = false;
        try {
            (void)bridge.screenshot(bad);
        } catch (const std::invalid_argument&) { threw = true; }
        CHECK(threw);
    }
    bool rectThrew = false;
    try {
        (void)bridge.screenshot("/tmp/shot.png", std::nullopt, Wgui::Bridge::ScreenshotRect{0, 0, 0, 100});
    } catch (const std::invalid_argument&) { rectThrew = true; }
    CHECK(rectThrew);

    bool offlineThrew = false;
    try {
        (void)bridge.screenshot("/tmp/shot.png");
    } catch (const std::runtime_error&) { offlineThrew = true; }
    CHECK(offlineThrew);

    const std::string url = bridge.url();
    const uint16_t port = static_cast<uint16_t>(std::stoul(url.substr(url.rfind(':') + 1)));
    Peer peer(port, bridge.token());
    REQUIRE(eventually([&] {
        bridge.tick();
        return peer.open.load();
    }));

    peer.socket.sendText(nlohmann::json{{"req", 1}, {"op", "hello"}, {"protocol", 2}}.dump());
    REQUIRE(eventually([&] {
        bridge.tick();
        for (const auto& msg : peer.takeJson())
            if (msg.contains("req") && msg["req"] == 1) return msg.value("ok", false);
        return false;
    }));

    // Responder thread simulates Electron/Vue receiving `screenshot`, sending an unrelated `tree` request
    // alongside `screenshotResult` so we verify non-matching events are preserved for the next `tick()`.
    nlohmann::json capturedEvent;
    std::thread responder([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline) {
            for (const auto& msg : peer.takeJson()) {
                if (msg.value("event", "") == "screenshot") {
                    capturedEvent = msg;
                    peer.socket.sendText(nlohmann::json{{"req", 9001}, {"op", "tree"}}.dump());
                    peer.socket.sendText(nlohmann::json{{"req", 9002},
                                                        {"op", "screenshotResult"},
                                                        {"id", msg.at("id")},
                                                        {"ok", true},
                                                        {"path", "/tmp/wgui-unit-shot.png"},
                                                        {"width", 320},
                                                        {"height", 240}}
                                             .dump());
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });

    const auto result = bridge.screenshot("/tmp/wgui-unit-shot.png", std::string("inspector"),
                                          Wgui::Bridge::ScreenshotRect{10.0, 20.0, 320.0, 240.0});
    responder.join();

    REQUIRE(capturedEvent.value("event", "") == "screenshot");
    CHECK(capturedEvent.value("target", "") == "inspector");
    REQUIRE(capturedEvent.at("rect").is_object());
    CHECK(capturedEvent.at("rect").at("x") == 10.0);
    CHECK(capturedEvent.at("rect").at("width") == 320.0);
    CHECK(result.path == "/tmp/wgui-unit-shot.png");
    CHECK(result.width == 320u);
    CHECK(result.height == 240u);

    // Interleaved `tree` request must still be answered by subsequent Bridge::tick(), plus screenshotResult ack.
    bool gotDeferredTreeReply = false;
    bool gotResultAck = false;
    REQUIRE(eventually([&] {
        bridge.tick();
        for (const auto& msg : peer.takeJson()) {
            if (msg.contains("req") && msg["req"] == 9001 && msg.value("ok", false)) gotDeferredTreeReply = true;
            if (msg.contains("req") && msg["req"] == 9002 && msg.value("ok", false)) gotResultAck = true;
        }
        return gotDeferredTreeReply && gotResultAck;
    }));
    CHECK(gotDeferredTreeReply);
    CHECK(gotResultAck);

    // Error response propagation from client.
    std::thread failResponder([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline) {
            for (const auto& msg : peer.takeJson()) {
                if (msg.value("event", "") == "screenshot") {
                    peer.socket.sendText(nlohmann::json{{"req", 9003},
                                                        {"op", "screenshotResult"},
                                                        {"id", msg.at("id")},
                                                        {"ok", false},
                                                        {"error", "Panel 'packages-1' is not visible"}}
                                             .dump());
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    });

    std::string errMsg;
    try {
        (void)bridge.screenshot("/tmp/wgui-unit-fail.png", std::string("packages-1"));
    } catch (const std::runtime_error& err) { errMsg = err.what(); }
    failResponder.join();
    CHECK(errMsg == "Panel 'packages-1' is not visible");

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Wgui_BridgeTraceParamLinkHandlesStringsCoercionAndComponents, Lattice::Fixture) {
    Lattice::Context runtime;
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Panel, composeTestPanel>("Panel"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Group, composeTestGroup>("Group"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Window, composeTestWindow>("Window"), "Wgui");
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    const auto wguiId = runtime.nodes.factory.folder(rootId, "Wgui");

    struct Source {
        std::string color = "#17a7cc";
        int64_t step = 42;
        glm::vec3 pos{3.5f, 1.0f, -2.0f};
    } source;
    struct Target {
        std::string color;
        double stepF = 0.0;
        double posX = 0.0;
        int64_t bounded = 5;
    } target;

    auto srcBuild = Lattice::NodeBuild{rootId, runtime.nodes}.emplace<Source>("src");
    *srcBuild.ref() = source;
    const auto srcColorId = srcBuild.param("color", &Source::color).id();
    const auto srcStepId = srcBuild.param("step", &Source::step).id();
    const auto srcPosId = srcBuild.param("pos", &Source::pos).id();

    auto dstBuild = Lattice::NodeBuild{rootId, runtime.nodes}.emplace<Target>("dst");
    *dstBuild.ref() = target;
    const auto dstColorId = dstBuild.param("color", &Target::color).id();
    const auto dstStepFId = dstBuild.param("stepF", &Target::stepF).id();
    const auto dstPosXId = dstBuild.param("posX", &Target::posX).id();
    const Lattice::ExportId dstBoundedId =
        dstBuild.param("bounded", &Target::bounded).range(int64_t{0}, int64_t{50}).id();

    REQUIRE(runtime.nodes.exports.link(dstColorId, srcColorId, "/src/color"));
    REQUIRE(runtime.nodes.exports.link(dstStepFId, srcStepId, "/src/step"));
    REQUIRE(runtime.nodes.exports.link(dstPosXId, srcPosId, "/src/pos.x", 0));
    REQUIRE(runtime.nodes.exports.link(dstBoundedId, srcStepId, "/src/step"));
    // Next write exceeds dstBounded's range [0..50], keeping bounded at 42 while src/step becomes 100 -> stale.
    REQUIRE(runtime.nodes.exports.set(srcStepId, Lattice::Value{int64_t{100}}));

    ActionRouter router(Lattice::ExportsView(runtime.nodes), wguiId);
    Wgui::PageInput input;
    Wgui::Bridge bridge(makeWguiRuntime(runtime.nodes, wguiId), wguiId, router, input);

    const std::string url = bridge.url();
    const uint16_t port = static_cast<uint16_t>(std::stoul(url.substr(url.rfind(':') + 1)));
    Peer peer(port, bridge.token());
    REQUIRE(eventually([&] {
        bridge.tick();
        return peer.open.load();
    }));

    auto sendReq = [&](nlohmann::json msg) { peer.socket.sendText(msg.dump()); };
    auto waitReply = [&](int reqId) -> nlohmann::json {
        nlohmann::json reply;
        REQUIRE(eventually([&] {
            bridge.tick();
            for (const auto& msg : peer.takeJson()) {
                if (msg.contains("req") && msg["req"] == reqId) {
                    reply = msg;
                    return true;
                }
            }
            return false;
        }));
        return reply;
    };

    sendReq({{"req", 1}, {"op", "hello"}, {"protocol", 2}});
    REQUIRE(waitReply(1).at("ok") == true);

    sendReq({{"req", 2}, {"op", "node"}, {"id", dstBuild.id()}});
    const auto nodeReply = waitReply(2);
    REQUIRE(nodeReply.at("ok") == true);

    std::unordered_map<std::string, std::string> states;
    std::unordered_map<std::string, std::string> paths;
    for (const auto& entry : nodeReply.at("result").at("exports")) {
        if (entry.contains("path")) paths[entry.at("name").get<std::string>()] = entry.at("path").get<std::string>();
        if (entry.contains("link") && !entry.at("link").is_null())
            states[entry.at("name").get<std::string>()] = entry.at("link").at("through").at("state").get<std::string>();
    }
    const std::string expectedPrefix = '/' + Lattice::TreeView{runtime.nodes}.label(dstBuild.id()) + '/';
    CHECK(paths.at("color") == expectedPrefix + "color");
    CHECK(paths.at("stepF") == expectedPrefix + "stepF");
    CHECK(states.at("color") == "ready");
    CHECK(states.at("stepF") == "ready");
    CHECK(states.at("posX") == "ready");
    CHECK(states.at("bounded") == "stale");

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Wgui_BarCatalogContextScopeAndBindForwarding, Lattice::Fixture) {
    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    const auto wguiId = runtime.nodes.factory.folder(rootId, "Wgui");
    const auto toolsId = runtime.nodes.factory.folder(rootId, "Tools");
    bool flag = true;
    {
        Lattice::NodeBuild build{toolsId, runtime.nodes};
        build.action("run", [](Lattice::ActionContext&, const std::string&) {}, {"path"});
        build.param("flag", flag);
    }

    BarTempDir dir("context-bars");
    BarTestIO files;
    dir.write("pkg/context.toml", R"(
[context.param.copy-path]
order = 1
command = "copy_path"
bind = "copy_path"
label = "context.copy_path"
locale = "lattice-wgui.inspector"

[context.param.sep]
order = 2
kind = "separator"

[context.param.extras]
kind = "menu"
order = 3
label = "Extras"

[context.param.toggle-flag]
menu = "extras"
order = 1
toggle = "/Tools/flag"
bind = "toggle_flag"
label = "Flag"

[context.param.deep]
kind = "menu"
menu = "extras"
order = 2
label = "Deep"

[context.param.run-tool]
menu = "extras/deep"
order = 1
action = "/Tools/run"
args = ["$exportPath"]
bind = "run_tool"
label = "Run"
)");

    Wgui::BarCatalog catalog(files.io, {dir.root / "pkg"});
    const auto contexts = catalog.projectContexts(Lattice::TreeView{runtime.nodes}, Lattice::ExportsView{runtime.nodes},
                                                  wguiId, nlohmann::json::array());
    REQUIRE(contexts.contains("param"));
    const auto& paramMenu = contexts.at("param");
    REQUIRE(paramMenu.size() == 3);
    CHECK(paramMenu[0].at("kind") == "command");
    CHECK(paramMenu[0].at("command") == "copy_path");
    CHECK(paramMenu[0].at("bind") == "copy_path");
    CHECK(paramMenu[1].at("kind") == "separator");
    CHECK(paramMenu[2].at("kind") == "group");
    CHECK(paramMenu[2].at("submenu") == true);
    REQUIRE(paramMenu[2].at("items").size() == 2);
    CHECK(paramMenu[2].at("items")[0].at("kind") == "toggle");
    CHECK(paramMenu[2].at("items")[0].at("bind") == "toggle_flag");
    const auto& deep = paramMenu[2].at("items")[1];
    CHECK(deep.at("kind") == "group");
    CHECK(deep.at("submenu") == true);
    CHECK(deep.at("items")[0].at("kind") == "action");
    CHECK(deep.at("items")[0].at("bind") == "run_tool");
    CHECK(deep.at("items")[0].at("args") == nlohmann::json::array({"$exportPath"}));

    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Wgui_SetWithSourceRebindSideAndNoLayoutCustomOps, Lattice::Fixture) {
    Lattice::Context runtime;
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Panel, composeTestPanel>("Panel"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Group, composeTestGroup>("Group"), "Wgui");
    runtime.nodes.blueprints.addImplementation(Lattice::implementation<Window, composeTestWindow>("Window"), "Wgui");

    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Wgui");
    ActionRouter router(Lattice::ExportsView(runtime.nodes), rootId);
    Wgui::PageInput input;
    Wgui::Bridge bridge(makeWguiRuntime(runtime.nodes, rootId), rootId, router, input);

    double srcVal = 1.0;
    double dstVal = 1.0;
    const auto srcExport = runtime.nodes.exports.param(rootId, "src_param", srcVal);
    const auto dstExport = runtime.nodes.exports.param(rootId, "dst_param", dstVal);
    REQUIRE(static_cast<bool>(runtime.nodes.exports.link(dstExport, srcExport, "/src_param")));

    bridge.addPanel("p1", "inspector", "g1", "main");
    bridge.addPanel("p2", "tree", "g2", "main");
    const auto winId = runtime.nodes.registry.find("main", rootId, runtime.nodes.blueprints.id<Window>());
    const auto g1 = runtime.nodes.registry.find("g1", winId, runtime.nodes.blueprints.id<Group>());
    const auto g2 = runtime.nodes.registry.find("g2", winId, runtime.nodes.blueprints.id<Group>());
    REQUIRE(g1 != Lattice::InvalidNodeId);
    REQUIRE(g2 != Lattice::InvalidNodeId);
    const auto g1Left = runtime.nodes.exports.find(g1, "left");
    const auto g1Right = runtime.nodes.exports.find(g1, "right");
    const auto g1Top = runtime.nodes.exports.find(g1, "top");
    const auto g1Bottom = runtime.nodes.exports.find(g1, "bottom");
    const auto g2Left = runtime.nodes.exports.find(g2, "left");
    const auto g2Right = runtime.nodes.exports.find(g2, "right");
    const auto g2Top = runtime.nodes.exports.find(g2, "top");
    const auto g2Bottom = runtime.nodes.exports.find(g2, "bottom");
    (void)runtime.nodes.exports.set(g1Left, Lattice::Value{0.0});
    (void)runtime.nodes.exports.set(g1Right, Lattice::Value{0.5});
    (void)runtime.nodes.exports.set(g1Top, Lattice::Value{0.0});
    (void)runtime.nodes.exports.set(g1Bottom, Lattice::Value{1.0});
    (void)runtime.nodes.exports.set(g2Left, Lattice::Value{0.5});
    (void)runtime.nodes.exports.set(g2Right, Lattice::Value{1.0});
    (void)runtime.nodes.exports.set(g2Top, Lattice::Value{0.0});
    (void)runtime.nodes.exports.set(g2Bottom, Lattice::Value{1.0});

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

    // `set` with `source` writes through a link and rejects a mismatched source.
    sendReq({{"req", 2}, {"op", "set"}, {"id", dstExport}, {"source", srcExport}, {"value", 4.5}});
    REQUIRE(waitReply(2).at("ok") == true);
    CHECK(srcVal == 4.5);

    sendReq({{"req", 3}, {"op", "set"}, {"id", dstExport}, {"source", dstExport}, {"value", 9.0}});
    const auto wrongSource = waitReply(3);
    CHECK(wrongSource.at("ok") == false);
    CHECK(wrongSource.at("error").at("code") == "Link");
    CHECK(srcVal == 4.5);

    // `set` with `&path` on a group side enforces same-axis rebindSide and rejects cross-axis.
    const Lattice::TreeView tree{runtime.nodes};
    const std::string g1Path = tree.path(g1).substr(tree.path(rootId).size());
    sendReq({{"req", 4}, {"op", "set"}, {"id", g2Left}, {"value", "&" + g1Path + "/right"}});
    REQUIRE(waitReply(4).at("ok") == true);
    REQUIRE(runtime.nodes.exports.link(g2Left) != nullptr);
    CHECK(runtime.nodes.exports.link(g2Left)->target == g1Right);

    sendReq({{"req", 5}, {"op", "set"}, {"id", g2Left}, {"value", "&" + g1Path + "/top"}});
    const auto crossAxis = waitReply(5);
    CHECK(crossAxis.at("ok") == false);
    CHECK(crossAxis.at("error").at("code") == "Link");

    // Legacy layout customOps are completely removed from Protocol.
    int req = 10;
    for (const auto* legacyOp :
         {"addPanel", "removePanel", "arrangeTree", "setLinked", "rebindSide", "setWindow", "removeWindow"}) {
        sendReq({{"req", req}, {"op", legacyOp}});
        const auto reply = waitReply(req++);
        CHECK(reply.at("ok") == false);
        CHECK(reply.at("error").at("code") == "Protocol");
    }

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}
