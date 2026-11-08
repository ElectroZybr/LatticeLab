#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <array>
#include <atomic>
#include <asio.hpp>
#include <fabric/Endpoint.hpp>
#include <cstdlib>
#include <future>
#include <limits>
#include <thread>
#include <vector>

// A round trip of an N-byte message to an echo endpoint on another thread over loopback TCP.
// Both sides poll without sleeping: the cost of the library, comparable to Control.bench.
// `socket` — blocking asio TCP with a size in front: the floor the library is measured against.
namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;

struct Payload { std::vector<std::byte> bytes; };

Payload generate(size_t n) {
    Payload payload{std::vector<std::byte>(n)};
    for (size_t i = 0; i < n; ++i) payload.bytes[i] = std::byte(i * 31);
    return payload;
}

bool same(const Payload& expected, const Payload& actual) { return expected.bytes == actual.bytes; }

void await(Fabric::Endpoint& endpoint, const auto& result) {
    while (result.status() == Async::Completion::Status::Pending) endpoint.serve();
}

template<int Backend>
struct EchoOf : Lattice::Fixture {
    using Input = Payload;
    static constexpr bool Reuse = true;
    // FABRIC_BENCH_HOST — another host of this machine: RDMA-CM finds an RDMA device (Soft-RoCE) by its IP.
    static std::string listen() {
        const char* host = std::getenv("FABRIC_BENCH_HOST");
        return std::string{Backend == 0 ? "tcp" : "ucx"} + "://" + (host ? host : "127.0.0.1") + ":0";
    }
    const std::string Listen = listen();
    Fabric::Endpoint self{Listen};
    std::atomic<bool> stop{false};
    std::jthread echo;
    std::optional<Fabric::Peer> peer;
    Payload in, out;

    explicit EchoOf(const Input& input) : in(input), out{std::vector<std::byte>(input.bytes.size())} {
        const auto token = Fabric::Token::random();
        std::promise<std::string> bound;
        auto port = bound.get_future();
        echo = std::jthread([this, token, size = input.bytes.size(), bound = std::move(bound)]() mutable {
            Fabric::Endpoint node{Listen};
            auto back = node.expect(token);
            bound.set_value(node.address());
            std::vector<std::byte> buffer(size);
            while (!stop) {
                auto received = back.receive(0, buffer);
                while (received.status() == Async::Completion::Status::Pending && !stop) node.serve();
                if (stop || received.status() != Async::Completion::Status::Ready) break;
                auto sent = back.send(0, std::span{buffer}.first(received.get()));
                while (sent.status() == Async::Completion::Status::Pending && !stop) node.serve();
            }
        });
        peer.emplace(self.connect(port.get(), token));
    }
    ~EchoOf() {
        stop = true;
        echo = {};
    }
};
using Echo = EchoOf<0>;
using UcxEcho = EchoOf<1>;

// asio's transfer_all reads and writes by 64 KiB: the floor asks the kernel for everything at once.
size_t whole(const asio::error_code& error, size_t) { return error ? 0 : std::numeric_limits<size_t>::max(); }

struct Socket : Lattice::Fixture {
    using Input = Payload;
    static constexpr bool Reuse = true;
    asio::io_context io;
    std::jthread echo;
    asio::ip::tcp::socket socket{io};
    Payload in, out;

    explicit Socket(const Input& input) : in(input), out{std::vector<std::byte>(input.bytes.size())} {
        asio::ip::tcp::acceptor acceptor{io, {asio::ip::make_address("127.0.0.1"), 0}};
        const auto port = acceptor.local_endpoint().port();
        echo = std::jthread([accepting = std::move(acceptor)]() mutable {
            auto peer = accepting.accept();
            peer.set_option(asio::ip::tcp::no_delay(true));
            std::vector<std::byte> buffer;
            uint64_t size = 0;
            asio::error_code error;
            while (asio::read(peer, asio::buffer(&size, sizeof size), error) == sizeof size) {
                buffer.resize(size);
                asio::read(peer, asio::buffer(buffer), whole);
                std::array<asio::const_buffer, 2> reply{asio::buffer(&size, sizeof size), asio::buffer(buffer)};
                asio::write(peer, reply, whole);
            }
        });
        socket.connect({asio::ip::make_address("127.0.0.1"), port});
        socket.set_option(asio::ip::tcp::no_delay(true));
    }
};

}
BENCH_GROUP(Fabric) { bench.config.sizes = {16, 1'024, 65'536, 1'048'576, 16'777'216}; }

BENCH_WORK(Fabric, RoundTrip, Payload, "round trip of an N-byte message over loopback") {
    work.input(generate);
    work.check(same);
    work.reference("socket");
}
BENCH_IMPLEMENTATION(Fabric, RoundTrip, "endpoint", Echo) {
    impl.output([](Echo& d) { return d.out; });
    impl.measure([](Echo& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        auto received = d.peer->receive(0, d.out.bytes);
        auto sent = d.peer->send(0, d.in.bytes);
        await(d.self, sent);
        await(d.self, received);
    });
}
BENCH_IMPLEMENTATION(Fabric, RoundTrip, "socket", Socket) {
    impl.output([](Socket& d) { return d.out; });
    impl.measure([](Socket& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        uint64_t size = d.in.bytes.size();
        std::array<asio::const_buffer, 2> request{asio::buffer(&size, sizeof size), asio::buffer(d.in.bytes)};
        asio::write(d.socket, request, whole);
        asio::read(d.socket, asio::buffer(&size, sizeof size));
        asio::read(d.socket, asio::buffer(d.out.bytes), whole);
    });
}
#ifdef FABRIC_UCX
BENCH_IMPLEMENTATION(Fabric, RoundTrip, "ucx", UcxEcho) {
    impl.output([](UcxEcho& d) { return d.out; });
    impl.measure([](UcxEcho& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        auto received = d.peer->receive(0, d.out.bytes);
        auto sent = d.peer->send(0, d.in.bytes);
        await(d.self, sent);
        await(d.self, received);
    });
}
#endif
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
