#include <lattice-test/Tests.hpp>
// Fabric endpoints over loopback in one thread, without any runtime.
#include <chrono>
#include <cstdlib>
#include <fabric/Endpoint.hpp>
#include <optional>
#include <vector>

namespace {

using Status = Async::Completion::Status;
using Code = Fabric::Error::Code;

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

// The code a failed result carries; nullopt when it did not fail with Fabric::Error.
std::optional<Code> codeOf(const auto& result) {
    try {
        result.get();
    } catch (const Fabric::Error& error) { return error.code; } catch (...) {
    }
    return std::nullopt;
}

// Every scheme this build carries: each test runs once per backend.
std::vector<std::string> schemes() {
    std::vector<std::string> result{"tcp"};
    try {
        Fabric::Endpoint probe{"ucx://127.0.0.1:0"};
        result.push_back("ucx");
    } catch (const Fabric::Error&) {}
    return result;
}

// FABRIC_TEST_HOST — another host of this machine: RDMA-CM finds an RDMA device (Soft-RoCE) by its IP.
std::string host() {
    const char* given = std::getenv("FABRIC_TEST_HOST");
    return given ? given : "127.0.0.1";
}
std::string local(const std::string& scheme) { return scheme + "://" + host() + ":0"; }

struct Pair {
    Fabric::Endpoint listener;
    Fabric::Endpoint dialer;
    Fabric::Token token = Fabric::Token::random();
    Fabric::Peer in = listener.expect(token);
    Fabric::Peer out = dialer.connect(listener.address(), token);

    explicit Pair(const std::string& scheme, Fabric::Limits limits = {})
        : listener(local(scheme), limits), dialer(local(scheme)) {}
    bool connected() {
        return pump(listener, dialer, [&] {
            return in.status() == Fabric::Peer::Status::Ready && out.status() == Fabric::Peer::Status::Ready;
        });
    }
};

}

TEST(Fabric_tagsKeepTheirOrder, Lattice::Fixture) {
    for (const auto& scheme : schemes()) {
        Pair pair{scheme};
        const auto first = pattern(1000, 1), second = pattern(3000, 2), other = pattern(10, 3);
        // Sent before the peer even connects, received partly before and partly after arrival.
        auto s1 = pair.out.send(7, first);
        auto s2 = pair.out.send(9, other);
        auto s3 = pair.out.send(7, second);
        std::vector<std::byte> a(4096), b(4096), c(16);
        auto r1 = pair.in.receive(7, a);
        REQUIRE(pair.connected(), "the token connects the two");
        REQUIRE(pump(pair.listener, pair.dialer,
                     [&] { return resolved(s1) && resolved(s2) && resolved(s3) && resolved(r1); }),
                "sends finish");
        auto r2 = pair.in.receive(7, b);
        auto r3 = pair.in.receive(9, c);
        REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(r2) && resolved(r3); }), "held messages arrive");
        CHECK(r1.get() == first.size() && std::equal(first.begin(), first.end(), a.begin()), "first of tag 7");
        CHECK(r2.get() == second.size() && std::equal(second.begin(), second.end(), b.begin()), "second of tag 7");
        CHECK(r3.get() == other.size() && std::equal(other.begin(), other.end(), c.begin()), "tag 9 on its own");
        const auto stats = pair.out.stats();
        CHECK(stats.messagesSent == 3 && stats.bytesSent == 4010, "the sender counts what went");
        CHECK(pair.in.stats().messagesReceived == 3 && pair.in.stats().held == 0, "the receiver holds nothing left");
    }
}

TEST(Fabric_largeMessageIntoCallerMemory, Lattice::Fixture) {
    for (const auto& scheme : schemes()) {
        Pair pair{scheme};
        const auto data = pattern(64 << 20, 5);
        std::vector<std::byte> into(data.size());
        auto received = pair.in.receive(1, into);
        auto sent = pair.out.send(1, data);
        REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(sent) && resolved(received); }),
                "64 MiB arrive");
        CHECK(sent.status() == Status::Ready && received.get() == data.size() && into == data, "the bytes are intact");
    }
}

TEST(Fabric_largeMessageDoesNotHoldOtherTags, Lattice::Fixture) {
    for (const auto& scheme : schemes()) {
        Pair pair{scheme};
        REQUIRE(pair.connected());
        const auto large = pattern(64 << 20, 1), small = pattern(64, 2);
        std::vector<std::byte> intoLarge(large.size()), intoSmall(small.size());
        auto bigReceived = pair.in.receive(1, intoLarge);
        auto smallReceived = pair.in.receive(2, intoSmall);
        auto bigSent = pair.out.send(1, large);
        auto smallSent = pair.out.send(2, small);
        REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(smallReceived); }), "the small one arrives");
        CHECK(!resolved(bigReceived), "while the large one still goes");
        REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(bigReceived) && resolved(bigSent); }));
        CHECK(intoLarge == large && intoSmall == small, "both intact");
    }
}

TEST(Fabric_receiveOfUnknownSize, Lattice::Fixture) {
    for (const auto& scheme : schemes()) {
        Pair pair{scheme};
        const auto early = pattern(5000, 1), late = pattern(3 << 20, 2), empty = std::vector<std::byte>{};
        auto s1 = pair.out.send(4, early);
        REQUIRE(pair.connected());
        REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(s1); }));
        auto heldOne = pair.in.receive(4);
        auto waiting = pair.in.receive(4);
        auto none = pair.in.receive(4);
        auto s2 = pair.out.send(4, late);
        auto s3 = pair.out.send(4, empty);
        REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(waiting) && resolved(none); }));
        CHECK(heldOne.get() == early, "a held message moves into the result");
        CHECK(waiting.get() == late, "a posted one is read into its own buffer");
        CHECK(none.status() == Status::Ready && none.get().empty(), "an empty message is a message");
    }
}

TEST(Fabric_strangerIsRefused, Lattice::Fixture) {
    for (const auto& scheme : schemes()) {
        Pair pair{scheme};
        REQUIRE(pair.connected(), "the expected peer connects");
        auto stranger = pair.dialer.connect(pair.listener.address(), Fabric::Token::random());
        auto again = pair.dialer.connect(pair.listener.address(), pair.token);
        REQUIRE(pump(pair.listener, pair.dialer,
                     [&] {
                         return stranger.status() == Fabric::Peer::Status::Closed &&
                                again.status() == Fabric::Peer::Status::Closed;
                     }),
                "an unknown and a used token are refused");
        CHECK(stranger.reason().find("refused") != std::string::npos, "the reason says so");
        CHECK(codeOf(stranger.send(1, pattern(4, 0))) == Code::Closed, "a closed peer fails at once");
    }
}

TEST(Fabric_addressesAreChecked, Lattice::Fixture) {
    for (const auto& scheme : schemes()) {
        const auto codeOfAddress = [](const std::string& address) -> std::optional<Code> {
            try {
                Fabric::Endpoint endpoint{address};
            } catch (const Fabric::Error& error) { return error.code; }
            return std::nullopt;
        };
        CHECK(codeOfAddress("ofi://somewhere:1") == Code::Unsupported, "a scheme not carried");
        CHECK(codeOfAddress("127.0.0.1:7402") == Code::Address, "no scheme");
        CHECK(codeOfAddress(scheme + "://" + host()) == Code::Address, "no port");
        Fabric::Endpoint taken{local(scheme)};
        CHECK(codeOfAddress(taken.address()) == Code::Address, "a port taken");
        CHECK(taken.address().starts_with(scheme + "://" + host() + ":") && !taken.address().ends_with(":0"),
              "the port taken is told");
    }
}

TEST(Fabric_tooLargeForTheBufferFailsOnlyThatReceive, Lattice::Fixture) {
    for (const auto& scheme : schemes()) {
        Pair pair{scheme, {.message = 1 << 20}};
        const auto big = pattern(200 << 10, 1), small = pattern(100, 2);
        std::vector<std::byte> tiny(10), enough(100);
        auto r1 = pair.in.receive(3, tiny);
        auto r2 = pair.in.receive(3, enough);
        auto s1 = pair.out.send(3, big);
        auto s2 = pair.out.send(3, small);
        REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(r1) && resolved(r2); }),
                "both receives resolve");
        CHECK(codeOf(r1) == Code::DoesNotFit, "the large message does not fit");
        CHECK(r2.get() == small.size() && enough == small, "the next one arrives intact");
        CHECK(pair.in.status() == Fabric::Peer::Status::Ready, "the connection stays");
        Fabric::Endpoint limited{local(scheme), {.message = 16}};
        auto refused = limited.connect(pair.listener.address(), Fabric::Token::random()).send(1, pattern(17, 0));
        CHECK(codeOf(refused) == Code::TooLarge, "a message over the limit is not sent");
    }
}

TEST(Fabric_cancelEndsWaitingReceives, Lattice::Fixture) {
    for (const auto& scheme : schemes()) {
        Pair pair{scheme};
        REQUIRE(pair.connected());
        std::vector<std::byte> a(16), b(16);
        auto first = pair.in.receive(6, a);
        auto second = pair.in.receive(6);
        auto otherTag = pair.in.receive(7, b);
        pair.in.cancel(6);
        CHECK(codeOf(first) == Code::Cancelled && codeOf(second) == Code::Cancelled, "receives of the tag end");
        CHECK(!resolved(otherTag), "another tag still waits");
        const auto data = pattern(16, 4);
        auto sent = pair.out.send(6, data);
        std::vector<std::byte> later(16);
        auto again = pair.in.receive(6, later);
        REQUIRE(pump(pair.listener, pair.dialer, [&] { return resolved(again); }), "the tag works after cancel");
        CHECK(later == data);
    }
}

TEST(Fabric_unexpectedLimitStopsReading, Lattice::Fixture) {
    for (const auto& scheme : schemes()) {
        Pair pair{scheme, {.unexpected = 64 << 10}};
        std::vector<std::vector<std::byte>> sent;
        std::vector<Async::Result<void>> sends;
        for (unsigned i = 0; i < 64; ++i) {
            sent.push_back(pattern(32 << 10, i));
            sends.push_back(pair.out.send(i % 4, sent.back()));
        }
        REQUIRE(pair.connected(), "connected");
        pump(pair.listener, pair.dialer, [] { return false; }, std::chrono::milliseconds{200});
        // UCX keeps a rendezvous message at its sender: only TCP holds what arrives.
        if (scheme == "tcp") CHECK(pair.in.stats().held <= 64 << 10, "no more is held than the limit");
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
}

TEST(Fabric_lossMidTransferFailsBothSides, Lattice::Fixture) {
    for (const auto& scheme : schemes()) {
        const auto data = pattern(128 << 20, 9);
        std::vector<std::byte> into(data.size());
        std::optional<Fabric::Endpoint> listener{std::in_place, local(scheme)};
        Fabric::Endpoint dialer{local(scheme)};
        const auto token = Fabric::Token::random();
        auto in = listener->expect(token);
        auto out = dialer.connect(listener->address(), token);
        REQUIRE(pump(*listener, dialer,
                     [&] {
                         return in.status() == Fabric::Peer::Status::Ready &&
                                out.status() == Fabric::Peer::Status::Ready;
                     }),
                "connected before the loss");
        auto received = in.receive(1, into);
        auto sent = out.send(1, data);
        // UCX over shared memory moves 128 MiB within one progress: it loses the message just announced.
        const int rounds = scheme == "tcp" ? 20 : 0;
        for (int i = 0; i < rounds; ++i) {
            listener->serve();
            dialer.serve();
        }
        REQUIRE(!resolved(sent), "the transfer is still going");
        listener.reset();
        CHECK(codeOf(received) == Code::Closed, "the receiver's result fails with its endpoint");
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        while (!resolved(sent) && std::chrono::steady_clock::now() < until) dialer.serve(std::chrono::milliseconds{10});
        CHECK(codeOf(sent) == Code::Closed && out.status() == Fabric::Peer::Status::Closed,
              "the sender sees the loss instead of hanging");
        CHECK(in.status() == Fabric::Peer::Status::Closed && in.send(1, data).status() == Status::Failed,
              "a peer outliving its endpoint is closed");
    }
}
