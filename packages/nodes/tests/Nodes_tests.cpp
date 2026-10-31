#include <lattice-test/Tests.hpp>
// A node ready at start: its files written once, the user's values kept, a busy port named.
#include <filesystem>
#include <nodes/KnownNodes.hpp>
#include <nodes/Network.hpp>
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
