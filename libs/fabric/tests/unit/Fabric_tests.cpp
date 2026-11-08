#include <lattice-test/Tests.hpp>
// Fabric endpoints over loopback in one thread, without any runtime.
#include <chrono>
#include <fabric/Endpoint.hpp>
#include <optional>
#include <vector>

namespace {

using Status = Async::Completion::Status;

std::vector<std::byte> pattern(size_t size, unsigned seed) {
    std::vector<std::byte> bytes(size);
    for (size_t i = 0; i < size; ++i) bytes[i] = std::byte((i * 31 + seed) & 0xff);
    return bytes;
}

// Serves both endpoints until `done` holds; false on timeout.
bool pump(Fabric::Endpoint& a, Fabric::Endpoint& b, auto&& done,
          std::chrono::milliseconds timeout = std::chrono::milliseconds{5000}) {
    const auto until = std::chrono::steady_clock::now() + timeout;
    while (!done()) {
        if (std::chrono::steady_clock::now() > until) return false;
        a.serve();
        b.serve();
    }
    return true;
}

bool resolved(const auto& result) { return result.status() != Status::Pending; }

struct Pair {
    Fabric::Endpoint listener;
    Fabric::Endpoint dialer;
    Fabric::Token token = Fabric::Token::random();
    Fabric::Peer in = listener.expect(token);
    Fabric::Peer out = dialer.connect("127.0.0.1", listener.port(), token);

    explicit Pair(Fabric::Limits limits = {}) : listener("127.0.0.1", 0, limits) {}
    bool connected() {
        return pump(listener, dialer, [&] {
            return in.status() == Fabric::Peer::Status::Ready && out.status() == Fabric::Peer::Status::Ready;
        });
    }
};

}

TEST(Fabric_tagsKeepTheirOrder, Lattice::Fixture) {
    Pair pair;
    const auto first = pattern(1000, 1), second = pattern(3000, 2), other = pattern(10, 3);
    // Sent before the peer even connects, received partly before and partly after arrival.
    auto s1 = pair.out.send(7, first);
    auto s2 = pair.out.send(9, other);
    auto s3 = pair.out.send(7, second);
    std::vector<std::byte> a(4096), b(4096), c(16);
    auto r1 = pair.in.receive(7, a);
    REQUIRE(pair.connected(), "the token connects the two");
    REQUIRE(
        pump(pair.listener, pair.dialer, [&] { return resolved(s1) && resolved(s2) && resolved(s3) && resolved(r1); }),
        "sends finish");
    auto r2 = pair.in.receive(7, b);
    auto r3 = pair.in.receive(9, c);
    REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(r2) && resolved(r3); }), "held messages arrive");
    CHECK(r1.get() == first.size() && std::equal(first.begin(), first.end(), a.begin()), "first of tag 7");
    CHECK(r2.get() == second.size() && std::equal(second.begin(), second.end(), b.begin()), "second of tag 7");
    CHECK(r3.get() == other.size() && std::equal(other.begin(), other.end(), c.begin()), "tag 9 on its own");
}

TEST(Fabric_largeMessageIntoCallerMemory, Lattice::Fixture) {
    Pair pair;
    const auto data = pattern(64 << 20, 5);
    std::vector<std::byte> into(data.size());
    auto received = pair.in.receive(1, into);
    auto sent = pair.out.send(1, data);
    REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(sent) && resolved(received); }), "64 MiB arrive");
    CHECK(sent.status() == Status::Ready && received.get() == data.size() && into == data, "the bytes are intact");
}

TEST(Fabric_strangerIsRefused, Lattice::Fixture) {
    Pair pair;
    REQUIRE(pair.connected(), "the expected peer connects");
    auto stranger = pair.dialer.connect("127.0.0.1", pair.listener.port(), Fabric::Token::random());
    auto again = pair.dialer.connect("127.0.0.1", pair.listener.port(), pair.token);
    REQUIRE(pump(pair.listener, pair.dialer,
                 [&] {
                     return stranger.status() == Fabric::Peer::Status::Closed &&
                            again.status() == Fabric::Peer::Status::Closed;
                 }),
            "an unknown and a used token are refused");
    CHECK(stranger.reason().find("refused") != std::string::npos, "the reason says so");
    auto sent = stranger.send(1, pattern(4, 0));
    CHECK(sent.status() == Status::Failed, "a closed peer fails at once");
}

TEST(Fabric_tooLargeForTheBufferFailsOnlyThatReceive, Lattice::Fixture) {
    Pair pair;
    const auto big = pattern(200 << 10, 1), small = pattern(100, 2);
    std::vector<std::byte> tiny(10), enough(100);
    auto r1 = pair.in.receive(3, tiny);
    auto r2 = pair.in.receive(3, enough);
    auto s1 = pair.out.send(3, big);
    auto s2 = pair.out.send(3, small);
    REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(r1) && resolved(r2); }), "both receives resolve");
    CHECK(r1.status() == Status::Failed, "the large message does not fit");
    CHECK(r2.get() == small.size() && enough == small, "the next one arrives intact");
    CHECK(pair.in.status() == Fabric::Peer::Status::Ready, "the connection stays");
}

TEST(Fabric_unexpectedLimitStopsReading, Lattice::Fixture) {
    Pair pair{{.unexpected = 64 << 10}};
    std::vector<std::vector<std::byte>> sent;
    std::vector<Async::Result<void>> sends;
    for (unsigned i = 0; i < 64; ++i) {
        sent.push_back(pattern(32 << 10, i));
        sends.push_back(pair.out.send(i % 4, sent.back()));
    }
    REQUIRE(pair.connected(), "connected");
    pump(pair.listener, pair.dialer, [] { return false; }, std::chrono::milliseconds{200});
    // 2 MiB sent, 64 KiB may be held: the rest waits in the sockets.
    std::vector<std::vector<std::byte>> got(64, std::vector<std::byte>(32 << 10));
    std::vector<Async::Result<size_t>> receives;
    for (unsigned i = 0; i < 64; ++i) receives.push_back(pair.in.receive(i % 4, got[i]));
    REQUIRE(pump(pair.listener, pair.dialer,
                 [&] {
                     for (auto& r : receives)
                         if (!resolved(r)) return false;
                     return true;
                 }),
            "every message arrives once receives are posted");
    bool same = true;
    for (unsigned i = 0; i < 64; ++i) same = same && receives[i].status() == Status::Ready && got[i] == sent[i];
    CHECK(same, "in order per tag and intact");
}

TEST(Fabric_lossMidTransferFailsBothSides, Lattice::Fixture) {
    const auto data = pattern(128 << 20, 9);
    std::vector<std::byte> into(data.size());
    std::optional<Fabric::Endpoint> listener{std::in_place};
    Fabric::Endpoint dialer;
    const auto token = Fabric::Token::random();
    auto in = listener->expect(token);
    auto out = dialer.connect("127.0.0.1", listener->port(), token);
    auto received = in.receive(1, into);
    auto sent = out.send(1, data);
    for (int i = 0; i < 20; ++i) {
        listener->serve();
        dialer.serve();
    }
    REQUIRE(!resolved(sent), "the transfer is still going");
    listener.reset();
    CHECK(received.status() == Status::Failed, "the receiver's result fails with its endpoint");
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (!resolved(sent) && std::chrono::steady_clock::now() < until) dialer.serve();
    CHECK(sent.status() == Status::Failed && out.status() == Fabric::Peer::Status::Closed,
          "the sender sees the loss instead of hanging");
    CHECK(in.status() == Fabric::Peer::Status::Closed && in.send(1, data).status() == Status::Failed,
          "a peer outliving its endpoint is closed");
}
