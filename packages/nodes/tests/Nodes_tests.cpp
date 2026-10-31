#include <lattice-test/Tests.hpp>
// A node ready at start: its files written once, the user's values kept, a busy port named.
#include <filesystem>
#include <nodes/KnownNodes.hpp>
#include <nodes/Network.hpp>
#include <nodes/Session.hpp>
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
        static Document document;
        document = io.read(fs::path{known.directory} / "self.toml");
        return document.get(key);
    }
};

Nodes::Network network(std::string listen) {
    Nodes::Network result{
        "test", {}, [](std::string_view) { return std::string{}; }, [] { return Control::Keys::generate(); }};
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
                     Document{Lattice::Object{{"listen", Lattice::Value{std::string{"tcp://127.0.0.1:9000"}}},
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

// The parts of a session cross the network whole; a broken body is an error, not a guess.
TEST(Nodes_sessionPartsCrossTheNetwork, Lattice::Fixture) {
    using Part = Nodes::Network::SessionPart;
    auto host = network("tcp://127.0.0.1:*");
    auto guest = network("tcp://127.0.0.1:*");
    host.pingPeriod = guest.pingPeriod = std::chrono::milliseconds{20};
    host.start();
    const auto link = guest.connect(host.address(), host.publicKey());
    REQUIRE(settle(host, guest, [&] { return host.requests().size() == 1; }));
    host.answer(host.requests().front().key, Nodes::Network::Answer::Once);
    REQUIRE(settle(host, guest, [&] { return guest.peer(link)->state == Nodes::Network::State::Ready; }));

    std::vector<Nodes::Network::SessionMessage> got;
    REQUIRE(guest.sendSession(link, 7, Part::Line, Nodes::SessionWire::text("ls")));
    REQUIRE(settle(host, guest,
                   [&] {
                       for (auto& message : host.sessionMessages()) got.push_back(std::move(message));
                       return !got.empty();
                   }),
            "the line arrives");
    REQUIRE(got.front().session == 7 && got.front().part == Part::Line);
    REQUIRE(Nodes::SessionWire::text(got.front().body) == "ls");

    const Console::Terminal::Menu menu{
        .command = "trust", .name = "trust", .current = "", .options = {"a", "b"}, .selected = 1};
    const auto back = Nodes::SessionWire::menu(Nodes::SessionWire::menu(menu));
    REQUIRE(back.command == menu.command && back.options == menu.options && back.selected == 1,
            "a menu survives the wire");
    const auto completion = Nodes::SessionWire::completion(Nodes::SessionWire::completion({"c", {"cd", "cli"}}));
    REQUIRE((completion.text == "c" && completion.lines == std::vector<std::string>{"cd", "cli"}));

    auto truncated = Nodes::SessionWire::menu(menu);
    truncated.resize(truncated.size() / 2);
    bool refused = false;
    try {
        Nodes::SessionWire::menu(truncated);
    } catch (const std::exception&) { refused = true; }
    REQUIRE(refused, "a truncated part is refused");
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
