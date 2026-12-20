#include <lattice-test/Tests.hpp>

#include <Lattice/Composition.hpp>
#include <Lattice/kernel/Context.hpp>
#include <Lattice/kernel/PackageManager.hpp>
#include <chrono>
#include <cli/Command.hpp>
#include <filesystem>
#include <format>
#include <functional>
#include <nodes/Network.hpp>
#include <nodes/Node.hpp>
#include <nodes-cli/Session.hpp>
#include <nodes-cli/Sessions.hpp>
#include <random>
#include <thread>

using namespace Lattice;

namespace {

namespace fs = std::filesystem;

struct TempWorkdir : Lattice::Fixture {
    fs::path previous = fs::current_path();
    fs::path path = fs::temp_directory_path() / ("nodes-cli-tests-" + std::to_string(std::random_device{}()));

    TempWorkdir() {
        fs::create_directories(path);
        fs::current_path(path);
    }
    ~TempWorkdir() override {
        fs::current_path(previous);
        std::error_code error;
        fs::remove_all(path, error);
    }
};

Nodes::Network makeNetwork(std::string name) {
    Nodes::Network result{std::move(name), {}, Nodes::Network::Run{}, [] { return Control::Keys::generate(); }};
    result.listen = "tcp://127.0.0.1:*";
    result.beacon = false;
    return result;
}

bool settle(Nodes::Network& a, Nodes::Network& b, const std::function<bool()>& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (!done() && std::chrono::steady_clock::now() < until) {
        a.serve();
        b.serve();
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    return done();
}

} // namespace

TEST(NodesCli_sessionWireRoundTrip, Lattice::Fixture) {
    REQUIRE(NodesCli::SessionWire::text(NodesCli::SessionWire::text("ls")) == "ls");

    const Console::Terminal::Menu menu{
        .command = "trust", .name = "trust", .current = "", .options = {"a", "b"}, .selected = 1};
    const auto back = NodesCli::SessionWire::menu(NodesCli::SessionWire::menu(menu));
    REQUIRE(back.command == menu.command && back.options == menu.options && back.selected == 1,
            "a menu survives the wire");

    const auto completion = NodesCli::SessionWire::completion(NodesCli::SessionWire::completion({"c", {"cd", "cli"}}));
    REQUIRE((completion.text == "c" && completion.lines == std::vector<std::string>{"cd", "cli"}));

    auto truncated = NodesCli::SessionWire::menu(menu);
    truncated.resize(truncated.size() / 2);
    bool refused = false;
    try {
        NodesCli::SessionWire::menu(truncated);
    } catch (const std::exception&) { refused = true; }
    REQUIRE(refused, "a truncated part is refused");
}

TEST(NodesCli_execAndSessionBetweenTwoNetworks, Lattice::Fixture) {
    auto host = makeNetwork("host");
    auto guest = makeNetwork("guest");
    host.pingPeriod = guest.pingPeriod = std::chrono::milliseconds{20};
    host.start();

    Context runtime;
    const NodeId top = runtime.nodes.factory.folder(InvalidNodeId, "Root");
    Lattice::NodeBuild{top, runtime.nodes}.action("ping", [](ActionContext& ctx) { ctx.emit(Value{"pong"}); });
    auto commands = std::make_shared<Console::CommandDispatcher>();
    commands->setExports(Lattice::ExportsView{runtime.nodes});
    commands->setTree(TreeView{runtime.nodes});

    host.setRun([commands, &runtime, top](std::string_view line) {
        NodesCli::CaptureTerminal terminal;
        terminal.attach();
        terminal.setCurrent(top, TreeView{runtime.nodes}.path(top));
        commands->execute(terminal, line);
        return terminal.take();
    });

    Nodes::Node remoteOnGuest{guest};
    remoteOnGuest.address = host.address();
    remoteOnGuest.key = host.publicKey();
    remoteOnGuest.serve();

    REQUIRE(settle(host, guest, [&] { return host.requests().size() == 1; }));
    host.answer(host.requests().front().key, Nodes::Network::Answer::Once);
    const auto link = guest.incoming(host.publicKey()) ? *guest.incoming(host.publicKey()) : *remoteOnGuest.link();
    REQUIRE(settle(host, guest, [&] { return guest.peer(link)->state == Nodes::Network::State::Ready; }));

    auto execResult = guest.exec(link, "ping", std::chrono::seconds{2});
    REQUIRE(settle(host, guest, [&] { return execResult.status() != Async::Completion::Status::Pending; }));
    CHECK(execResult.get().find("pong") != std::string::npos, "remote exec runs CommandDispatcher via CaptureTerminal");

    const NodeId guestBranchId = 10;
    NodesCli::Sessions sessions(
        [&](std::string_view name) -> NodesCli::Sessions::Target {
            if (name == "host") return {guestBranchId, &remoteOnGuest};
            return {};
        },
        [&](NodeId id) -> Nodes::Network* { return id == guestBranchId ? &guest : nullptr; });

    const uint64_t sid = sessions.open("host");
    std::vector<Nodes::Network::SessionMessage> inbound;
    REQUIRE(settle(host, guest, [&] {
        for (auto& msg : host.sessionMessages()) inbound.push_back(std::move(msg));
        return !inbound.empty();
    }));
    REQUIRE(inbound.front().part == Nodes::Network::SessionPart::Open);

    NodesCli::ChannelTerminal hostTerminal;
    hostTerminal.peer = inbound.front().peer;
    hostTerminal.session = inbound.front().session;
    hostTerminal.attach();

    sessions.input(sid, {.line = "ls"});
    inbound.clear();
    REQUIRE(settle(host, guest, [&] {
        for (auto& msg : host.sessionMessages()) inbound.push_back(std::move(msg));
        return !inbound.empty();
    }));
    hostTerminal.receive(inbound.front().part, inbound.front().body);
    const auto polledInput = hostTerminal.poll();
    REQUIRE(polledInput.line == "ls", "line arrives into ChannelTerminal");

    hostTerminal.write("ok\n");
    for (const auto& [part, body] : hostTerminal.take())
        host.sendSession(hostTerminal.peer, hostTerminal.session, part, body);

    std::vector<Console::RemoteOutput> outputs;
    REQUIRE(settle(host, guest, [&] {
        for (auto& msg : guest.sessionMessages()) sessions.deliver(guestBranchId, msg);
        for (auto& out : sessions.poll(sid)) outputs.push_back(std::move(out));
        return !outputs.empty();
    }));
    REQUIRE(outputs.front().kind == Console::RemoteOutput::Kind::Text && outputs.front().text == "ok\n");

    sessions.input(sid, {.closed = true});
    runtime.nodes.ops.destroyBranch(top);
}

TEST(NodesCli_packageAttachesToMultipleNodesBranches, TempWorkdir) {
    const std::filesystem::path project = LAB_ROOT;
    DLLoader libraries;
    Context runtime;
    PackageManager packages{runtime.blueprints, libraries};
    for (const auto* name : {"stdio", "cli", "nodes", "nodes-cli"}) packages.scanDirectory(project / "packages" / name);
    packages.checkCandidates();
    REQUIRE((packages.loadCandidates() == 4), "StdIo, CLI, Nodes and Nodes-cli load");

    auto& nodes = runtime.nodes;
    const auto root = nodes.factory.folder(InvalidNodeId, "Root");
    nodes.builder.add(root, runtime.blueprints.resolve("StdIo"), "StdIo");
    nodes.builder.add(root, runtime.blueprints.resolve("CLI"), "CLI");
    const auto first = nodes.builder.add(root, runtime.blueprints.resolve("Nodes"), "Nodes");
    const auto second = nodes.builder.add(root, runtime.blueprints.resolve("Nodes"), "second");
    const auto adapter = nodes.builder.add(root, runtime.blueprints.resolve("Nodes-cli"), "Nodes-cli");
    nodes.ops.maintain();

    const auto netType = runtime.blueprints.id<Nodes::Network>();
    auto* firstNet = static_cast<Nodes::Network*>(nodes.factory.resolve(first, netType));
    auto* secondNet = static_cast<Nodes::Network*>(nodes.factory.resolve(second, netType));
    const TreeView tree{nodes};
    const std::string firstCmd = std::format("/{}/peers", tree.label(first));
    const std::string secondCmd = std::format("/{}/peers", tree.label(second));
    REQUIRE((firstNet && secondNet), "both Nodes branches resolved");
    REQUIRE(firstNet->run(firstCmd).find("no peers") != std::string::npos, "first Nodes branch runs CLI commands");
    REQUIRE(secondNet->run(secondCmd).find("no peers") != std::string::npos, "second Nodes branch runs CLI commands");
    REQUIRE((nodes.exports.find(adapter, "session") != InvalidExportId), "Nodes-cli exports session action");

    nodes.ops.destroyBranch(adapter);
    bool detached = false;
    try {
        firstNet->run(firstCmd);
    } catch (const std::exception&) { detached = true; }
    REQUIRE(detached, "retiring Nodes-cli detaches command handler");

    nodes.ops.destroyBranch(root);
}
