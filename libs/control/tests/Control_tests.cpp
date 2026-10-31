#include <lattice-test/Tests.hpp>
// Control messages and the network of endpoints over loopback, without any runtime.
#include <chrono>
#include <control/Beacon.hpp>
#include <control/Channel.hpp>
#include <control/Endpoint.hpp>
#include <control/Handshake.hpp>
#include <string>
#include <optional>
#include <random>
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

TEST(Control_unencryptedEndpointsTalk, Lattice::Fixture) {
    const auto hostKeys = Control::Keys::generate(), workerKeys = Control::Keys::generate();
    Control::Endpoint host(hostKeys, "tcp://127.0.0.1:*", false);
    Control::Endpoint worker(workerKeys, "tcp://127.0.0.1:*", false);
    const auto toWorker = host.connect(worker.address(), workerKeys.publicKey);
    host.send(toWorker, textMessage("tree"));
    auto request = await(worker, {&host});
    REQUIRE((request && text(*request) == "tree"), "no key check: the message gets through");
    REQUIRE((worker.keyOf(request->peer) == ""), "the key of the sender is unproven, so unknown");
    worker.allow(hostKeys.publicKey);
    REQUIRE((worker.allows(hostKeys.publicKey) && !worker.allows("not a key")), "the allow list stays to ask");

    // An encrypted node and an unencrypted one never connect.
    Control::Endpoint secure(Control::Keys::generate(), "tcp://127.0.0.1:*");
    const auto toSecure = host.connect(secure.address(), workerKeys.publicKey);
    host.send(toSecure, textMessage("dt 1"));
    REQUIRE((!await(secure, {&host}, std::chrono::milliseconds{300})), "mismatched encryption");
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

// Two nodes, each with its channel; `serve` pumps both until `done` or the timeout.
struct Pair {
    Control::Keys hostKeys = Control::Keys::generate(), workerKeys = Control::Keys::generate();
    Control::Endpoint hostEnd{hostKeys, "tcp://127.0.0.1:*"}, workerEnd{workerKeys, "tcp://127.0.0.1:*"};
    Control::Channel host{hostEnd}, worker{workerEnd};
    Control::PeerId toWorker = 0;

    Pair() {
        workerEnd.allow(hostKeys.publicKey);
        toWorker = hostEnd.connect(workerEnd.address(), workerKeys.publicKey);
    }

    bool serve(auto&& done, std::chrono::milliseconds timeout = std::chrono::milliseconds{2000}) {
        const auto until = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < until) {
            host.serve();
            worker.serve();
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        return false;
    }
};

constexpr uint16_t Echo = 1, Later = 2, Note = 16;

std::string decodeText(Control::Reader& reader) { return reader.string(); }

bool pending(const auto& result) { return result.status() == Async::Completion::Status::Pending; }

template<class Error>
bool failsWith(const auto& result) {
    try {
        result.get();
    } catch (const Error&) { return true; } catch (...) {
    }
    return false;
}

TEST(Control_channelRequestsAndEvents, Lattice::Fixture) {
    Pair pair;
    std::optional<Control::Channel::Request> kept;
    std::string noted;
    pair.worker.onRequest(Echo, [](Control::Channel::Request& request) {
        auto reader = request.read();
        auto value = reader.string();
        request.reply([&](Control::Writer& writer) { writer.string(value + "!"); });
    });
    pair.worker.onRequest(Later, [&](Control::Channel::Request& request) { kept.emplace(std::move(request)); });
    pair.worker.on(Note, [&](Control::PeerId, Control::Reader& reader) { noted = reader.string(); });

    const auto timeout = std::chrono::milliseconds{2000};
    auto echo = pair.host.request<std::string>(pair.toWorker, Echo, textMessage("tree"), timeout, decodeText);
    auto later = pair.host.request<std::string>(pair.toWorker, Later, textMessage(""), timeout, decodeText);
    pair.host.send(pair.toWorker, Control::message(Note, [](Control::Writer& writer) { writer.string("hi"); }));
    REQUIRE((pair.serve([&] { return !pending(echo) && kept && !noted.empty(); })), "answered and delivered");
    REQUIRE((echo.get() == "tree!" && noted == "hi"), "the answer is decoded, the event handled");
    REQUIRE((pending(later)), "a request kept by its handler waits");

    // Answered later, from another thread.
    std::thread([&] { kept->reply([](Control::Writer& writer) { writer.string("done"); }); }).join();
    REQUIRE((pair.serve([&] { return !pending(later); }) && later.get() == "done"), "the late answer arrives");

    auto unknown = pair.host.request<std::string>(pair.toWorker, 99, textMessage(""), timeout, decodeText);
    REQUIRE((pair.serve([&] { return !pending(unknown); })), "an unknown kind is answered");
    REQUIRE((failsWith<Control::Channel::Refused>(unknown)), "with a refusal");
}

TEST(Control_channelFailsWhatWaits, Lattice::Fixture) {
    Pair pair;
    std::vector<Control::Channel::Request> kept;
    pair.worker.onRequest(Later, [&](Control::Channel::Request& request) { kept.push_back(std::move(request)); });
    pair.worker.onRequest(Echo, [](Control::Channel::Request&) { throw std::runtime_error("no tree"); });

    auto thrown = pair.host.request<std::string>(pair.toWorker, Echo, textMessage(""), std::chrono::milliseconds{2000},
                                                 decodeText);
    REQUIRE((pair.serve([&] { return !pending(thrown); }) && failsWith<Control::Channel::Refused>(thrown)),
            "a throwing handler refuses with its reason");

    auto slow = pair.host.request<std::string>(pair.toWorker, Later, textMessage(""), std::chrono::milliseconds{50},
                                               decodeText);
    REQUIRE((pair.serve([&] { return !pending(slow); })), "expires");
    REQUIRE((failsWith<Control::Channel::Timeout>(slow)), "with a timeout");
    kept.front().reply([](Control::Writer& writer) { writer.string("late"); });
    pair.serve([] { return false; }, std::chrono::milliseconds{50});
    REQUIRE((failsWith<Control::Channel::Timeout>(slow)), "a late answer changes nothing");

    auto dropped = pair.host.request<std::string>(pair.toWorker, Later, textMessage(""),
                                                  std::chrono::milliseconds{2000}, decodeText);
    REQUIRE((pair.serve([&] { return kept.size() == 2; })), "kept");
    kept.pop_back();
    REQUIRE((pair.serve([&] { return !pending(dropped); }) && failsWith<Control::Channel::Refused>(dropped)),
            "a request dropped unanswered is refused");

    auto left = pair.host.request<std::string>(pair.toWorker, Later, textMessage(""), std::chrono::milliseconds{2000},
                                               decodeText);
    std::optional<Async::Result<std::string>> fromThread;
    std::thread([&] {
        fromThread = pair.host.request<std::string>(pair.toWorker, Later, textMessage(""),
                                                    std::chrono::milliseconds{2000}, decodeText);
    }).join();
    REQUIRE((pair.serve([&] { return kept.size() == 3; })), "both are sent, the one of another thread too");
    pair.host.fail(pair.toWorker, "the node left");
    REQUIRE((!pending(left) && !pending(*fromThread)), "fail resolves what waits at once");
    REQUIRE((failsWith<std::runtime_error>(left)), "with the reason");
}

}

TEST(Control_announcementRefusesOtherDatagrams, Lattice::Fixture) {
    const Control::Announcement sent{.name = "desk", .port = 7401, .key = std::string(40, 'k'), .instance = 42};
    const auto decoded = Control::Announcement::decode(sent.encode());
    REQUIRE(decoded && decoded->name == "desk" && decoded->port == 7401 && decoded->instance == 42);
    auto bytes = sent.encode();
    bytes[0] = std::byte{0};
    REQUIRE(!Control::Announcement::decode(bytes), "another magic is not an announcement");
    bytes = sent.encode();
    bytes.pop_back();
    REQUIRE(!Control::Announcement::decode(bytes), "a truncated datagram is skipped");
}

TEST(Control_beaconsHearEachOther, Lattice::Fixture) {
    // The port of the nodes: one firewall rule for them and this test; a running node's own
    // announcements are told apart by the instance.
    const uint64_t instance = std::random_device{}() | (uint64_t(std::random_device{}()) << 32);
    Control::Beacon first, second;
    REQUIRE(first.announce({.name = "first", .port = 7401, .instance = instance}));
    bool heard = false;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (!heard && std::chrono::steady_clock::now() < until) {
        for (const auto& one : second.receive())
            heard |= one.announcement.instance == instance && one.announcement.name == "first" && !one.host.empty();
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    REQUIRE(heard, "multicast loops back to this machine; nothing heard — the firewall drops UDP 7400?");
}
