#include <lattice-test/Tests.hpp>
// A node ready at start: its files written once, the user's values kept, a busy port named.
#include <filesystem>
#include <nodes/KnownNodes.hpp>
#include <nodes/Network.hpp>
#include <nodes/Piece.hpp>
#include <nodes/PullSink.hpp>
#include <nodes/Summary.hpp>
#include <chrono>
#include <functional>
#include <random>
#include <thread>
#include <stdio/IOSubsystem.hpp>
#include <stdio/TomlParser.hpp>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

// KnownNodes keeps `user/nodes` under the working directory: each test gets its own.
struct Workdir : Lattice::Fixture {
    fs::path previous = fs::current_path();
    fs::path path = fs::temp_directory_path() / ("nodes-tests-" + std::to_string(std::random_device{}()));
    TomlParser toml;
    IOSubsystem io{{&toml}};
    Nodes::KnownNodes known{io};

    Workdir() {
        fs::create_directories(path);
        fs::current_path(path);
    }
    ~Workdir() override {
        fs::current_path(previous);
        std::error_code error;
        fs::remove_all(path, error);
    }

    const Lattice::Value* self(std::string_view key) const {
        static Lattice::Document document;
        document = io.read(fs::path{known.directory} / "self.toml");
        return document.get(key);
    }
};

Nodes::Network network(std::string listen, std::string name = "test") {
    Nodes::Network result{
        std::move(name), {}, [](std::string_view) { return std::string{}; }, [] { return Control::Keys::generate(); }};
    result.listen = std::move(listen);
    result.beacon = false;
    return result;
}

// Serves both until `done`, at most two seconds.
bool settle(Nodes::Network& a, Nodes::Network& b, const std::function<bool()>& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (!done() && std::chrono::steady_clock::now() < until) {
        a.serve();
        b.serve();
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    return done();
}

}

TEST(Nodes_prepareWritesDefaults, Workdir) {
    std::vector<std::string> failures;
    fixture.known.prepare(failures);
    REQUIRE(failures.empty());
    REQUIRE(fs::exists(fs::path{fixture.known.directory} / "self.key"));
    REQUIRE(fixture.self("listen") && fixture.self("listen")->get<std::string>() == fixture.known.defaultListen);
    REQUIRE(fixture.self("name") && !fixture.self("name")->get<std::string>().empty());
}

TEST(Nodes_prepareKeepsUserValues, Workdir) {
    fs::create_directories(fixture.known.directory);
    fixture.io.write(fs::path{fixture.known.directory} / "self.toml",
                     Lattice::Document{Lattice::Object{{"listen", Lattice::Value{std::string{"tcp://127.0.0.1:9000"}}},
                                                       {"encrypt", Lattice::Value{false}}}});
    std::vector<std::string> failures;
    fixture.known.prepare(failures);
    REQUIRE(failures.empty());
    REQUIRE(fixture.self("listen")->get<std::string>() == "tcp://127.0.0.1:9000", "the user's listen stays");
    REQUIRE(fixture.self("encrypt") && !fixture.self("encrypt")->get<bool>(), "other keys stay");
    REQUIRE(fixture.self("name"), "the missing name is written");
}

TEST(Nodes_busyPortIsNamed, Lattice::Fixture) {
    auto first = network("tcp://127.0.0.1:*");
    first.start();
    auto second = network(first.address());
    try {
        second.start();
        REQUIRE(false, "the port is taken");
    } catch (const Lattice::ExceptionBase& failure) {
        REQUIRE(std::string{failure.what()}.find(first.address()) != std::string::npos, "the error names the address");
    }
}

TEST(Nodes_strangerAsksAndWaitsForTheAnswer, Lattice::Fixture) {
    for (const auto answer : {Nodes::Network::Answer::Trust, Nodes::Network::Answer::Reject}) {
        auto host = network("tcp://127.0.0.1:*");
        auto guest = network("tcp://127.0.0.1:*");
        host.pingPeriod = guest.pingPeriod = std::chrono::milliseconds{20};
        host.start();
        const auto link = guest.connect(host.address(), host.publicKey());
        const auto state = [&] { return guest.peer(link)->state; };
        REQUIRE(settle(host, guest, [&] { return host.requests().size() == 1; }), "the stranger is a request");
        REQUIRE(settle(host, guest, [&] { return state() == Nodes::Network::State::Asking; }), "it knows it waits");
        REQUIRE(!guest.message(link, "early"), "nothing is served before the answer");
        host.answer(host.requests().front().key, answer);
        const auto expected =
            answer == Nodes::Network::Answer::Trust ? Nodes::Network::State::Ready : Nodes::Network::State::Refused;
        REQUIRE(settle(host, guest, [&] { return state() == expected; }), "the answer reaches it");
        REQUIRE(host.requests().empty());
    }
}

// The parts of a session cross the network whole; an empty handler refuses run/exec cleanly.
TEST(Nodes_sessionPartsCrossTheNetwork, Lattice::Fixture) {
    using Part = Nodes::Network::SessionPart;
    Nodes::Network bare{"bare", {}, Nodes::Network::Run{}, [] { return Control::Keys::generate(); }};
    bare.listen = "tcp://127.0.0.1:*";
    bare.beacon = false;
    bool refusedRun = false;
    try {
        bare.run("pwd");
    } catch (const std::exception&) { refusedRun = true; }
    REQUIRE(refusedRun, "an empty command handler fails on run");

    auto host = network("tcp://127.0.0.1:*");
    auto guest = network("tcp://127.0.0.1:*");
    host.pingPeriod = guest.pingPeriod = std::chrono::milliseconds{20};
    host.start();
    const auto link = guest.connect(host.address(), host.publicKey());
    REQUIRE(settle(host, guest, [&] { return host.requests().size() == 1; }));
    host.answer(host.requests().front().key, Nodes::Network::Answer::Once);
    REQUIRE(settle(host, guest, [&] { return guest.peer(link)->state == Nodes::Network::State::Ready; }));

    Control::Bytes payload;
    Control::Writer{payload}.string("ls");
    std::vector<Nodes::Network::SessionMessage> got;
    REQUIRE(guest.sendSession(link, 7, Part::Line, payload));
    REQUIRE(settle(host, guest,
                   [&] {
                       for (auto& message : host.sessionMessages()) got.push_back(std::move(message));
                       return !got.empty();
                   }),
            "the session part arrives");
    REQUIRE(got.front().session == 7 && got.front().part == Part::Line);
    Control::Reader reader{got.front().body};
    REQUIRE(reader.string() == "ls");
    reader.finish();

    bare.setRun({});
    bare.start();
    const auto bareLink = guest.connect(bare.address(), bare.publicKey());
    REQUIRE(settle(bare, guest, [&] { return bare.requests().size() == 1; }));
    bare.answer(bare.requests().front().key, Nodes::Network::Answer::Once);
    REQUIRE(settle(bare, guest, [&] { return guest.peer(bareLink)->state == Nodes::Network::State::Ready; }));
    auto execResult = guest.exec(bareLink, "pwd", std::chrono::seconds{1});
    REQUIRE(settle(bare, guest, [&] { return execResult.status() != Async::Completion::Status::Pending; }));
    CHECK(execResult.status() == Async::Completion::Status::Failed, "empty command handler refuses remote exec");
}

// A node says what it is when the connection is ready and again when that changes.
TEST(Nodes_summaryReachesWhoTrustsIt, Lattice::Fixture) {
    using State = Lattice::Status::State;
    auto host = network("tcp://127.0.0.1:*");
    auto guest = network("tcp://127.0.0.1:*");
    host.pingPeriod = guest.pingPeriod = std::chrono::milliseconds{20};
    Nodes::Summary said{.devices = {{.name = "cpu0", .resources = "8 threads, 4 cores", .detail = "host"},
                                    {.name = "gpu0", .resources = "a GPU"}}};
    host.setSummary(said.encode());
    host.start();
    const auto link = guest.connect(host.address(), host.publicKey());
    REQUIRE(settle(host, guest, [&] { return host.requests().size() == 1; }));
    REQUIRE(guest.peer(link)->summary.empty(), "nothing is said to a node not trusted yet");
    host.answer(host.requests().front().key, Nodes::Network::Answer::Once);
    REQUIRE(settle(host, guest, [&] { return !guest.peer(link)->summary.empty(); }), "said once it is ready");
    REQUIRE((Nodes::Summary::decode(guest.peer(link)->summary) == said));

    said.devices[1].state = State::Lost;
    said.devices[1].detail = "device reset";
    host.setSummary(said.encode());
    REQUIRE(settle(host, guest, [&] { return Nodes::Summary::decode(guest.peer(link)->summary) == said; }),
            "a change is said again");

    auto broken = said.encode();
    broken.pop_back();
    bool refused = false;
    try {
        Nodes::Summary::decode(broken);
    } catch (const std::exception&) { refused = true; }
    REQUIRE(refused, "a broken summary is refused");
}

// Data goes by its own connection, asked for over the commands' one; it ends with the node.
TEST(Nodes_dataConnectionFollowsTheNode, Lattice::Fixture) {
    using Status = Async::Completion::Status;
    auto host = network("tcp://127.0.0.1:*");
    auto guest = network("tcp://127.0.0.1:*");
    host.pingPeriod = guest.pingPeriod = std::chrono::milliseconds{20};
    host.start();
    const auto link = guest.connect(host.address(), host.publicKey());
    REQUIRE(settle(host, guest, [&] { return host.requests().size() == 1; }));
    host.answer(host.requests().front().key, Nodes::Network::Answer::Once);
    REQUIRE(settle(host, guest, [&] { return guest.peer(link)->state == Nodes::Network::State::Ready; }));
    const auto resolved = [](const auto& result) { return result.status() != Status::Pending; };

    auto asked = guest.data(link);
    REQUIRE(settle(host, guest, [&] { return resolved(asked); }) && asked.status() == Status::Ready,
            "the data connection is made");
    auto shared = guest.data(link);
    REQUIRE((shared.status() == Status::Ready && shared.get() == asked.get()), "one connection per node");
    auto there = host.data(*host.incoming(guest.publicKey()));
    REQUIRE(there.status() == Status::Ready, "the other side holds it too");

    std::vector<std::byte> bytes(8 << 20), into(bytes.size());
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = std::byte(i * 13);
    auto received = there.get()->receive(5, into);
    auto sent = asked.get()->send(5, bytes);
    REQUIRE(settle(host, guest, [&] { return resolved(sent) && resolved(received); }), "8 MiB arrive");
    CHECK(received.status() == Status::Ready && into == bytes, "intact");

    auto echoing = guest.echo(link, 1024, 2);
    REQUIRE(settle(host, guest, [&] { return resolved(echoing); }) && echoing.status() == Status::Ready);
    std::vector<std::byte> back(1024);
    for (int round = 0; round < 2; ++round) {
        auto echoed = asked.get()->receive(Nodes::Network::EchoTag, back);
        auto out = asked.get()->send(Nodes::Network::EchoTag, std::span{bytes}.first(1024));
        REQUIRE(settle(host, guest, [&] { return resolved(out) && resolved(echoed); }));
        CHECK(echoed.status() == Status::Ready && std::equal(back.begin(), back.end(), bytes.begin()), "echoed");
    }

    // A version published here arrives there whole, and that node says so.
    auto channel = guest.pull(link, 3);
    REQUIRE(settle(host, guest, [&] { return resolved(channel); }) && channel.status() == Status::Ready);
    {
        Transfer::Cpu::Provider memory{Transfer::DomainId{1}};
        Transfer::Source source{Transfer::DatasetId{9, 2}, memory, {1 << 20, 1, 1}, {.buffers = 2}};
        Transfer::Fabric::Publisher publisher{source, *guest.dataPeer(link), 3, 1};
        for (int version = 0; version < 2; ++version) {
            auto arrived = asked.get()->receive(Nodes::PullSink::Tag);
            auto write = source.write();
            REQUIRE(write.has_value());
            write->publish(Transfer::Changes::full());
            REQUIRE(settle(host, guest,
                           [&] {
                               publisher.serve();
                               return resolved(arrived);
                           }),
                    "the version arrives");
            CHECK(arrived.status() == Status::Ready, "and that node says so");
        }
        publisher.close();
    }
    guest.stopPull(link, 3);
    auto unknown = guest.pull(link, 4, "gpu7");
    REQUIRE(settle(host, guest, [&] { return resolved(unknown); }));
    CHECK(unknown.status() == Status::Failed, "a device that node does not have");

    auto waiting = asked.get()->receive(9, into);
    host.leave();
    REQUIRE(settle(host, guest, [&] { return resolved(waiting); }), "the node leaving ends what waits");
    CHECK(waiting.status() == Status::Failed, "it fails");
    CHECK(guest.data(link).status() == Status::Failed, "no data connection to a node that left");
}

// Pieces of the topology go to trusted nodes and on to theirs; a version comes once.
TEST(Nodes_topologyPiecesGoRound, Lattice::Fixture) {
    auto hub = network("tcp://127.0.0.1:*", "hub");
    auto left = network("tcp://127.0.0.1:*", "left");
    auto right = network("tcp://127.0.0.1:*", "right");
    hub.pingPeriod = left.pingPeriod = right.pingPeriod = std::chrono::milliseconds{20};
    hub.start();
    const auto pump = [&](const std::function<bool()>& done) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{2};
        while (!done() && std::chrono::steady_clock::now() < until) {
            hub.serve();
            left.serve();
            right.serve();
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        return done();
    };
    for (auto* guest : {&left, &right}) {
        const auto link = guest->connect(hub.address(), hub.publicKey());
        REQUIRE(pump([&] { return hub.requests().size() == 1; }));
        hub.answer(hub.requests().front().key, Nodes::Network::Answer::Once);
        REQUIRE(pump([&] { return guest->peer(link)->state == Nodes::Network::State::Ready; }));
    }
    Topology::Summary piece{.node = "left", .version = 3, .devices = {"cpu0", "gpu0"}};
    piece.links.push_back({.from = "cpu0",
                           .to = {"left", "gpu0"},
                           .cost = {.latency = std::chrono::microseconds{10}, .bandwidth = 12e9, .transport = "pcie"},
                           .measured = {.independence = 0.25},
                           .send = {"pool"},
                           .recv = {"compute"}});
    piece.executors = {{"cpu0", "pool", 16, true}, {"gpu0", "compute", 1, false}};
    left.setPiece(piece.version, Nodes::PieceWire::encode(piece));
    std::vector<Nodes::Network::Piece> got;
    REQUIRE(pump([&] {
                for (auto& arrived : right.pieces()) got.push_back(std::move(arrived));
                return !got.empty();
            }),
            "left's piece reaches right through the hub");
    const auto decoded = Nodes::PieceWire::decode(got.front().bytes);
    CHECK(decoded.node == "left" && decoded.version == 3 && decoded.devices.size() == 2 && decoded.links.size() == 1,
          "the piece arrives whole");
    CHECK(decoded.links.front().cost.bandwidth == 12e9 && decoded.links.front().to.device == "gpu0" &&
              decoded.links.front().cost.transport == "pcie" && decoded.links.front().measured.independence == 0.25,
          "with its costs");
    CHECK(decoded.executors == piece.executors && decoded.links.front().send == piece.links.front().send &&
              decoded.links.front().recv == piece.links.front().recv,
          "and who works in it");
    CHECK(hub.knownPieces().contains("left") && !hub.pieces().empty(), "the hub holds it too");

    left.setPiece(piece.version, Nodes::PieceWire::encode(piece));
    pump([] { return false; });
    CHECK(right.pieces().empty(), "the same version does not come again");
    piece.version = 4;
    left.setPiece(piece.version, Nodes::PieceWire::encode(piece));
    std::vector<Nodes::Network::Piece> newer;
    CHECK(pump([&] {
              for (auto& arrived : right.pieces()) newer.push_back(std::move(arrived));
              return !newer.empty();
          }),
          "a newer one does");
    auto broken = Nodes::PieceWire::encode(piece);
    broken.pop_back();
    bool refused = false;
    try {
        Nodes::PieceWire::decode(broken);
    } catch (const std::exception&) { refused = true; }
    CHECK(refused, "a broken piece is refused");
}
