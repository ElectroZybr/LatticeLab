#include <lattice-test/Tests.hpp>
// Control messages and the network of endpoints over loopback, without any runtime.
#include <chrono>
#include <control/Endpoint.hpp>
#include <control/Handshake.hpp>
#include <string>
#include <thread>
#include <vector>

namespace {

bool fails(auto&& run) {
    try {
        run();
    } catch (const Lattice::ExceptionBase&) { return true; }
    return false;
}

// The next message `endpoint` receives while all of `pumped` answer their key checks.
std::optional<Control::Message> await(Control::Endpoint& endpoint, std::vector<Control::Endpoint*> pumped,
                                      std::chrono::milliseconds timeout = std::chrono::milliseconds{2000}) {
    const auto until = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < until) {
        if (auto message = endpoint.receive()) return message;
        for (auto* other : pumped)
            if (auto stray = other->receive()) return std::nullopt;
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return std::nullopt;
}

std::string text(const Control::Message& message) {
    Control::Reader reader{message.bytes};
    return reader.string();
}

Control::Bytes textMessage(std::string_view value) {
    Control::Bytes out;
    Control::Writer{out}.string(value);
    return out;
}

TEST(Control_readerRefusesBadInput, Lattice::Fixture) {
    Control::Bytes out;
    Control::Writer{out}.string("abc");
    REQUIRE((fails([&] { Control::Reader{std::span{out}.first(5)}.string(); })), "truncated string");
    REQUIRE((fails([&] { Control::Reader{out}.finish(); })), "bytes left over");
    Control::Bytes count;
    Control::Writer{count}.u32(1u << 30);
    REQUIRE((fails([&] { Control::Reader{count}.count(8); })), "a count beyond the payload");
    Control::Bytes flag{std::byte{2}};
    REQUIRE((fails([&] { Control::Reader{flag}.boolean(); })), "a bool is 0 or 1");
}

TEST(Control_handshakeCompatibility, Lattice::Fixture) {
    Control::Handshake here{.instance = 7,
                            .name = "self",
                            .address = "tcp://127.0.0.1:7401",
                            .packages = {{"Nodes", 1, 2, 0}, {"CLI", 1, 0, 0}}};
    auto bytes = here.encode();
    Control::Reader reader{bytes};
    REQUIRE((reader.u16() == Control::Handshake::Type), "the type goes first");
    const auto there = Control::Handshake::decode(reader);
    REQUIRE((there.instance == 7 && there.name == "self" && there.address == "tcp://127.0.0.1:7401" &&
             there.packages.size() == 2),
            "round trip");
    REQUIRE((here.conflicts(there).empty()), "the same node is compatible");

    auto newer = there;
    newer.packages[0].minor = 9;
    newer.packages.push_back({"Shell", 3, 0, 0});
    REQUIRE((here.conflicts(newer).empty()), "minor versions and own packages do not conflict");
    newer.packages[1].major = 2;
    REQUIRE((here.conflicts(newer).size() == 1), "a common package of another major");

    // Another protocol is refused by its version alone: the rest is not read.
    auto future = Control::message(Control::Handshake::Type, [](Control::Writer& writer) {
        writer.u32(Control::Protocol + 1);
        writer.string("a layout of the future");
    });
    Control::Reader futureReader{future};
    futureReader.u16();
    REQUIRE((here.conflicts(Control::Handshake::decode(futureReader)).size() == 1), "another protocol");
}

TEST(Control_endpointsTalkBothWays, Lattice::Fixture) {
    const auto hostKeys = Control::Keys::generate(), workerKeys = Control::Keys::generate();
    Control::Endpoint host(hostKeys, "tcp://127.0.0.1:*");
    Control::Endpoint worker(workerKeys, "tcp://127.0.0.1:*");
    worker.allow(hostKeys.publicKey);

    const auto toWorker = host.connect(worker.address(), workerKeys.publicKey);
    REQUIRE((host.send(toWorker, textMessage("tree"))), "queued before the connection is up");
    auto request = await(worker, {&host});
    REQUIRE((request && text(*request) == "tree"), "the worker gets the request");
    REQUIRE((worker.keyOf(request->peer) == hostKeys.publicKey), "the sender is known by its key");

    // The connection carries the other way: the worker answers, then speaks on its own.
    REQUIRE((worker.send(request->peer, textMessage("Nodes"))), "answer");
    REQUIRE((worker.send(request->peer, textMessage("heartbeat"))), "an unsolicited message");
    auto answer = await(host, {&worker});
    auto event = await(host, {&worker});
    REQUIRE((answer && answer->peer == toWorker && text(*answer) == "Nodes"), "the host gets the answer");
    REQUIRE((event && text(*event) == "heartbeat"), "and the event after it");
    REQUIRE((!worker.send(12345, textMessage("lost"))), "an unknown peer");
}

TEST(Control_endpointRefusesUnknownKey, Lattice::Fixture) {
    const auto workerKeys = Control::Keys::generate();
    Control::Endpoint worker(workerKeys, "tcp://127.0.0.1:*");
    Control::Endpoint stranger(Control::Keys::generate(), "tcp://127.0.0.1:*");
    const auto peer = stranger.connect(worker.address(), workerKeys.publicKey);
    stranger.send(peer, textMessage("dt 1"));
    REQUIRE((!await(worker, {&stranger}, std::chrono::milliseconds{300})), "a key not allowed never gets through");
    REQUIRE((fails([&] { worker.allow("not a key"); })), "a malformed key");
}

}
