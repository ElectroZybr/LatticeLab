#include <lattice-test/Tests.hpp>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <atomic>
#include <chrono>
#include <cstring>
#include <ixwebsocket/IXWebSocket.h>
#include <lattice-tools/BasicTable.hpp>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>
#include <wgui/Protocol.hpp>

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

    Peer(uint16_t port, const std::string& token) {
        socket.setExtraHeaders({{"Origin", "wgui://app"}});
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

    std::vector<std::string> takeBinary() {
        std::vector<std::string> copy;
        {
            std::lock_guard lock(mutex);
            copy.swap(binaries);
        }
        return copy;
    }

    std::vector<nlohmann::json> inbox;

    std::vector<nlohmann::json> takeJson() {
        std::vector<std::string> copy;
        {
            std::lock_guard lock(mutex);
            copy.swap(messages);
        }
        for (const auto& text : copy) inbox.push_back(nlohmann::json::parse(text));
        std::vector<nlohmann::json> result;
        result.swap(inbox);
        return result;
    }
};

nlohmann::json sendReq(Wgui::Protocol& protocol, Peer& peer, int64_t reqId, const nlohmann::json& payload) {
    auto msg = payload;
    msg["req"] = reqId;
    peer.socket.sendText(msg.dump());
    nlohmann::json reply;
    REQUIRE(eventually([&] {
        protocol.tick(Wgui::Protocol::Clock::now());
        auto items = peer.takeJson();
        for (auto it = items.begin(); it != items.end(); ++it) {
            if (it->contains("req") && it->at("req") == reqId) {
                reply = std::move(*it);
                items.erase(it);
                peer.inbox.insert(peer.inbox.end(), std::make_move_iterator(items.begin()),
                                  std::make_move_iterator(items.end()));
                return true;
            }
        }
        peer.inbox.insert(peer.inbox.end(), std::make_move_iterator(items.begin()),
                          std::make_move_iterator(items.end()));
        return false;
    }));
    return reply;
}

TEST(Protocol_PrimitivesAndWatch, Lattice::Fixture) {
    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    struct Item { double gain = 1.5; };
    Lattice::NodeId itemId = Lattice::InvalidNodeId;
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto item = root.emplace<Item>("item");
        item.param("gain", &Item::gain).range(0.0, 10.0);
        item.action("ping",
                    [](Item&, Lattice::ActionContext& context, const std::string& v) {
                        context.emit(Lattice::Value{"pong:" + v});
                    },
                    {"arg"});
        itemId = item.id();
    }

    Wgui::Protocol protocol(makeWguiRuntime(runtime.nodes, rootId), rootId);
    bool sawReset = false;
    const auto obs = runtime.nodes.exports.observeParameters([&](Lattice::ExportId id, Lattice::ParamChange change) {
        if (change == Lattice::ParamChange::Reset) sawReset = true;
        protocol.notifyParamChanged(id);
    });
    Peer peer(protocol.port(), protocol.token());
    REQUIRE(eventually([&] { return peer.open.load(); }));

    const auto badHello = sendReq(protocol, peer, 1, {{"op", "hello"}, {"protocol", 999}});
    CHECK(!badHello.at("ok").get<bool>());
    CHECK(badHello.at("error").at("code") == "Protocol");

    const auto hello = sendReq(protocol, peer, 2, {{"op", "hello"}, {"protocol", Wgui::Protocol::Version}});
    REQUIRE(hello.at("ok").get<bool>());
    const auto& snapshot = hello.at("result").at("snapshot");
    CHECK(snapshot.contains("nodes"));
    CHECK(snapshot.contains("pending"));
    CHECK(snapshot.contains("revision"));
    CHECK(!snapshot.contains("windows"));
    CHECK(!snapshot.contains("panels"));
    CHECK(!snapshot.contains("panelBars"));
    CHECK(!snapshot.contains("locale"));

    const auto node = sendReq(protocol, peer, 3, {{"op", "node"}, {"id", itemId}});
    REQUIRE(node.at("ok").get<bool>());
    const auto& exports = node.at("result").at("exports");
    Lattice::ExportId gainId = Lattice::InvalidExportId;
    Lattice::ExportId pingId = Lattice::InvalidExportId;
    for (const auto& entry : exports) {
        if (entry.at("name") == "gain") gainId = entry.at("id").get<Lattice::ExportId>();
        if (entry.at("name") == "ping") pingId = entry.at("id").get<Lattice::ExportId>();
    }
    REQUIRE(gainId != Lattice::InvalidExportId);
    REQUIRE(pingId != Lattice::InvalidExportId);

    CHECK(sendReq(protocol, peer, 4, {{"op", "watch"}, {"ids", {gainId}}, {"hz", 60}}).at("ok").get<bool>());
    CHECK(sendReq(protocol, peer, 5, {{"op", "set"}, {"id", gainId}, {"value", 4.25}}).at("ok").get<bool>());

    bool sawWatchPush = false;
    REQUIRE(eventually([&] {
        protocol.tick(Wgui::Protocol::Clock::now());
        for (const auto& item : peer.takeJson()) {
            if (item.value("event", "") == "values" && item.at("values").contains(std::to_string(gainId)) &&
                item.at("values").at(std::to_string(gainId)) == 4.25) {
                sawWatchPush = true;
                return true;
            }
        }
        return false;
    }));
    CHECK(sawWatchPush);

    const auto badRange = sendReq(protocol, peer, 6, {{"op", "set"}, {"id", gainId}, {"value", 42.0}});
    CHECK(!badRange.at("ok").get<bool>());
    CHECK(badRange.at("error").at("code") == "Range");
    CHECK(badRange.at("error").contains("expected"));

    CHECK(sendReq(protocol, peer, 7, {{"op", "setLock"}, {"id", gainId}, {"locked", true}}).at("ok").get<bool>());
    CHECK(runtime.nodes.exports.locked(gainId));
    CHECK(sendReq(protocol, peer, 8, {{"op", "setLock"}, {"id", gainId}, {"locked", false}}).at("ok").get<bool>());
    CHECK(!runtime.nodes.exports.locked(gainId));
    CHECK(sendReq(protocol, peer, 9, {{"op", "reset"}, {"id", gainId}}).at("ok").get<bool>());
    CHECK(sawReset);
    CHECK(sendReq(protocol, peer, 10, {{"op", "unwatch"}, {"ids", {gainId}}}).at("ok").get<bool>());

    const auto invoked = sendReq(protocol, peer, 11, {{"op", "invoke"}, {"id", pingId}, {"args", {"ok"}}});
    REQUIRE(invoked.at("ok").get<bool>());
    CHECK(invoked.at("result") == nlohmann::json::array({"pong:ok"}));

    runtime.nodes.exports.unobserveParameters(obs);
    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Protocol_LinkReferencesUnlink, Lattice::Fixture) {
    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    struct Pair {
        double src = 3.0;
        double dst = 0.0;
    };
    Lattice::NodeId pairId = Lattice::InvalidNodeId;
    Lattice::ExportId srcId = Lattice::InvalidExportId;
    Lattice::ExportId dstId = Lattice::InvalidExportId;
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto node = root.emplace<Pair>("pair");
        srcId = node.param("src", &Pair::src).id();
        dstId = node.param("dst", &Pair::dst).id();
        pairId = node.id();
    }

    Wgui::Protocol protocol(makeWguiRuntime(runtime.nodes, rootId), rootId);
    Peer peer(protocol.port(), protocol.token());
    REQUIRE(eventually([&] { return peer.open.load(); }));
    REQUIRE(sendReq(protocol, peer, 1, {{"op", "hello"}, {"protocol", Wgui::Protocol::Version}}).at("ok").get<bool>());

    const auto badLink = sendReq(protocol, peer, 2, {{"op", "link"}, {"id", dstId}, {"target", ""}});
    CHECK(!badLink.at("ok").get<bool>());
    CHECK(badLink.at("error").at("code") == "Link");

    REQUIRE(sendReq(protocol, peer, 3, {{"op", "link"}, {"id", dstId}, {"target", "/pair/src"}}).at("ok").get<bool>());
    CHECK(runtime.nodes.exports.value(dstId).get<double>() == 3.0);

    const auto refs = sendReq(protocol, peer, 4, {{"op", "references"}, {"id", srcId}});
    REQUIRE(refs.at("ok").get<bool>());
    REQUIRE(refs.at("result").size() == 1);
    CHECK(refs.at("result")[0].at("id") == dstId);

    const auto desc = sendReq(protocol, peer, 5, {{"op", "node"}, {"id", pairId}});
    REQUIRE(desc.at("ok").get<bool>());
    bool checkedSrc = false, checkedDst = false;
    for (const auto& entry : desc.at("result").at("exports")) {
        if (entry.at("id") == srcId) {
            CHECK(entry.value("referenceCount", 0) == 1);
            checkedSrc = true;
        }
        if (entry.at("id") == dstId) {
            CHECK(entry.at("link").at("through").at("state") == "ready");
            CHECK(entry.at("link").at("through").at("source") == srcId);
            checkedDst = true;
        }
    }
    CHECK(checkedSrc);
    CHECK(checkedDst);

    REQUIRE(sendReq(protocol, peer, 6, {{"op", "unlink"}, {"id", dstId}}).at("ok").get<bool>());
    CHECK(!runtime.nodes.exports.link(dstId));
    CHECK(sendReq(protocol, peer, 7, {{"op", "references"}, {"id", srcId}}).at("result").empty());

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Protocol_BatchMutationGroup, Lattice::Fixture) {
    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    struct State {
        int64_t a = 0;
        int64_t b = 0;
    };
    Lattice::ExportId aId = Lattice::InvalidExportId;
    Lattice::ExportId bId = Lattice::InvalidExportId;
    Lattice::ExportId sumId = Lattice::InvalidExportId;
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto node = root.emplace<State>("state");
        aId = node.param("a", &State::a).id();
        bId = node.param("b", &State::b).id();
        sumId = node.action("sum",
                            [](State& s, Lattice::ActionContext& context) { context.emit(Lattice::Value{s.a + s.b}); });
    }

    std::vector<Lattice::MutationEvent> events;
    const uint64_t hookId =
        runtime.nodes.mutations.observe([&](const Lattice::MutationEvent& ev) { events.push_back(ev); });

    Wgui::Protocol protocol(makeWguiRuntime(runtime.nodes, rootId), rootId);
    Peer peer(protocol.port(), protocol.token());
    REQUIRE(eventually([&] { return peer.open.load(); }));
    REQUIRE(sendReq(protocol, peer, 1, {{"op", "hello"}, {"protocol", Wgui::Protocol::Version}}).at("ok").get<bool>());

    const auto batchReply = sendReq(protocol, peer, 2,
                                    {{"op", "batch"},
                                     {"label", "apply-ab"},
                                     {"kind", "edit"},
                                     {"ops",
                                      {{{"op", "set"}, {"id", aId}, {"value", 10}},
                                       {{"op", "link"}, {"id", bId}, {"target", "/state/a"}},
                                       {{"op", "invoke"}, {"id", sumId}}}}});
    REQUIRE(batchReply.at("ok").get<bool>());
    REQUIRE(batchReply.at("result").size() == 3);
    CHECK(batchReply.at("result")[2] == nlohmann::json::array({20}));
    CHECK(runtime.nodes.exports.value(aId).get<int64_t>() == 10);
    CHECK(runtime.nodes.exports.value(bId).get<int64_t>() == 10);

    int begins = 0, ends = 0, mutations = 0;
    std::string label;
    for (const auto& ev : events) {
        if (const auto* begin = std::get_if<Lattice::GroupBegin>(&ev)) {
            ++begins;
            label = begin->label;
        } else if (std::holds_alternative<Lattice::GroupCommit>(ev)) {
            ++ends;
        } else if (std::holds_alternative<Lattice::ParamMutation>(ev)) {
            ++mutations;
        }
    }
    CHECK(begins == 1);
    CHECK(ends == 1);
    CHECK(label == "apply-ab");
    CHECK(mutations >= 2);

    const auto nestedBatch =
        sendReq(protocol, peer, 3, {{"op", "batch"}, {"ops", {{{"op", "batch"}, {"ops", nlohmann::json::array()}}}}});
    CHECK(!nestedBatch.at("ok").get<bool>());
    CHECK(nestedBatch.at("error").at("code") == "Protocol");

    const auto nonMutation =
        sendReq(protocol, peer, 4, {{"op", "batch"}, {"ops", {{{"op", "watch"}, {"ids", {aId}}}}}});
    CHECK(!nonMutation.at("ok").get<bool>());
    CHECK(nonMutation.at("error").at("code") == "Protocol");

    runtime.nodes.mutations.unobserve(hookId);
    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Protocol_TableRowsAndSetCell, Lattice::Fixture) {
    Lattice::Context runtime;
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    Lattice::NodeId tableId = Lattice::InvalidNodeId;
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto table = root.emplace<Lattice::BasicTable>("atoms");
        table.ref()->addColumn<std::string>("name");
        table.ref()->addColumn<double>("mass");
        table.ref()->addRows(2);
        table.table();
        tableId = table.id();
    }

    Wgui::Protocol protocol(makeWguiRuntime(runtime.nodes, rootId), rootId);
    Peer peer(protocol.port(), protocol.token());
    REQUIRE(eventually([&] { return peer.open.load(); }));
    REQUIRE(sendReq(protocol, peer, 1, {{"op", "hello"}, {"protocol", Wgui::Protocol::Version}}).at("ok").get<bool>());

    REQUIRE(sendReq(protocol, peer, 2,
                    {{"op", "setCell"}, {"id", tableId}, {"row", 0}, {"column", "name"}, {"value", "Ar"}})
                .at("ok")
                .get<bool>());
    REQUIRE(sendReq(protocol, peer, 3,
                    {{"op", "setCell"}, {"id", tableId}, {"row", 0}, {"column", "mass"}, {"value", 39.95}})
                .at("ok")
                .get<bool>());

    const auto rowsReply = sendReq(protocol, peer, 4, {{"op", "rows"}, {"id", tableId}, {"first", 0}, {"count", 2}});
    REQUIRE(rowsReply.at("ok").get<bool>());
    CHECK(rowsReply.at("result").at("total") == 2);
    CHECK(rowsReply.at("result").at("rows")[0][0] == "Ar");
    CHECK(rowsReply.at("result").at("rows")[0][1] == 39.95);

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}

TEST(Protocol_TableBinaryStream, Lattice::Fixture) {
    struct LiveTable final : Lattice::Table {
        std::vector<float> values{1.0f, 2.0f, 3.0f, 4.0f};
        Lattice::TableType colType = Lattice::tableType<float>();
        uint64_t version = 1;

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
    const auto rootId = runtime.nodes.factory.folder(Lattice::InvalidNodeId, "Root");
    Lattice::NodeId tableNode = Lattice::InvalidNodeId;
    LiveTable* liveTable = nullptr;
    {
        Lattice::NodeBuild root{rootId, runtime.nodes};
        auto node = root.emplace<LiveTable>("live");
        liveTable = node.ref().get();
        node.table();
        tableNode = node.id();
    }

    Wgui::Protocol protocol(makeWguiRuntime(runtime.nodes, rootId), rootId);
    Peer peer(protocol.port(), protocol.token());
    REQUIRE(eventually([&] { return peer.open.load(); }));
    REQUIRE(sendReq(protocol, peer, 1, {{"op", "hello"}, {"protocol", Wgui::Protocol::Version}}).at("ok").get<bool>());

    const auto openReply = sendReq(protocol, peer, 2,
                                   {{"op", "channelOpen"},
                                    {"kind", "data"},
                                    {"node", tableNode},
                                    {"params", {{"first", 1}, {"count", 2}}},
                                    {"hz", 60}});
    REQUIRE(openReply.at("ok").get<bool>());
    REQUIRE(openReply.at("result").at("supported").get<bool>());
    const uint32_t channelId = openReply.at("result").at("channel").get<uint32_t>();
    REQUIRE(channelId > 0);
    CHECK(protocol.maxChannelHz() == 60.0);

    std::vector<std::string> packets;
    REQUIRE(eventually([&] {
        protocol.pushChannels(Wgui::Protocol::Clock::now(), true);
        auto next = peer.takeBinary();
        packets.insert(packets.end(), next.begin(), next.end());
        return !packets.empty();
    }));
    REQUIRE(packets.size() == 1);
    float f0 = 0, f1 = 0;
    std::memcpy(&f0, packets[0].data() + 56, 4);
    std::memcpy(&f1, packets[0].data() + 60, 4);
    CHECK((f0 == 2.0f && f1 == 3.0f));

    REQUIRE(sendReq(protocol, peer, 3, {{"op", "channelAck"}, {"channel", channelId}}).at("ok").get<bool>());
    liveTable->values[2] = 42.5f;
    ++liveTable->version;
    packets.clear();
    REQUIRE(eventually([&] {
        protocol.pushChannels(Wgui::Protocol::Clock::now(), true);
        auto next = peer.takeBinary();
        packets.insert(packets.end(), next.begin(), next.end());
        return !packets.empty();
    }));
    float updated = 0;
    std::memcpy(&updated, packets[0].data() + 60, 4);
    CHECK(updated == 42.5f);

    REQUIRE(sendReq(protocol, peer, 4, {{"op", "channelAck"}, {"channel", channelId}}).at("ok").get<bool>());
    REQUIRE(sendReq(protocol, peer, 5,
                    {{"op", "channelSend"}, {"channel", channelId}, {"params", {{"first", 3}, {"count", 1}}}})
                .at("ok")
                .get<bool>());
    packets.clear();
    REQUIRE(eventually([&] {
        protocol.pushChannels(Wgui::Protocol::Clock::now(), true);
        auto next = peer.takeBinary();
        packets.insert(packets.end(), next.begin(), next.end());
        return !packets.empty();
    }));
    float row3 = 0;
    std::memcpy(&row3, packets[0].data() + 56, 4);
    CHECK(row3 == 4.0f);

    REQUIRE(sendReq(protocol, peer, 6, {{"op", "channelClose"}, {"channel", channelId}}).at("ok").get<bool>());
    CHECK(protocol.maxChannelHz() == 0.0);

    peer.socket.stop();
    runtime.nodes.ops.destroyBranch(rootId);
}

} // namespace
