#include <lbm-runner/Benchmarks.hpp>
#include <lbm-runner/Main.hpp>
#include <atomic>
#include <control/Endpoint.hpp>
#include <future>
#include <thread>
#include <zmq.hpp>

// A round trip of an N-byte message to an echo node on another thread over loopback TCP.
// Both sides poll without sleeping: the cost of the library, not of a maintain period.
namespace {
using Lattice::Benchmarks::Phase;
using Lattice::Benchmarks::Run;

struct Payload { Control::Bytes bytes; };

Payload generate(size_t n) {
    Payload payload{Control::Bytes(n)};
    for (size_t i = 0; i < n; ++i) payload.bytes[i] = std::byte(i * 31);
    return payload;
}

bool same(const Payload& expected, const Payload& actual) { return expected.bytes == actual.bytes; }

/// Plain ZeroMQ, no keys: DEALER to an echoing ROUTER.
struct Zmq : Lattice::Fixture {
    using Input = Payload;
    static constexpr bool Reuse = true;
    zmq::context_t context;
    zmq::socket_t dealer{context, zmq::socket_type::dealer};
    std::atomic<bool> stop{false};
    std::jthread echo;
    Payload in, out;

    explicit Zmq(const Input& input) : in(input) {
        std::promise<std::string> address;
        auto bound = address.get_future();
        echo = std::jthread([this, address = std::move(address)]() mutable {
            zmq::socket_t router{context, zmq::socket_type::router};
            router.set(zmq::sockopt::linger, 0);
            router.bind("tcp://127.0.0.1:*");
            address.set_value(router.get(zmq::sockopt::last_endpoint));
            zmq::message_t route, body;
            while (!stop)
                if (router.recv(route, zmq::recv_flags::dontwait)) {
                    (void)router.recv(body);
                    router.send(route, zmq::send_flags::sndmore);
                    router.send(body, zmq::send_flags::none);
                }
        });
        dealer.set(zmq::sockopt::linger, 0);
        dealer.connect(bound.get());
    }
    ~Zmq() { stop = true; }
};

/// Control::Endpoint: CurveZMQ, an allow list, a message type in front.
struct Endpoint : Lattice::Fixture {
    using Input = Payload;
    static constexpr bool Reuse = true;
    Control::Keys keys = Control::Keys::generate();
    Control::Endpoint self{keys, "tcp://127.0.0.1:*"};
    std::atomic<bool> stop{false};
    std::jthread echo;
    Control::PeerId peer = 0;
    Payload in, out;

    explicit Endpoint(const Input& input) : in(input) {
        std::promise<std::pair<std::string, std::string>> bound;
        auto ready = bound.get_future();
        echo = std::jthread([this, bound = std::move(bound)]() mutable {
            const auto echoKeys = Control::Keys::generate();
            Control::Endpoint node(echoKeys, "tcp://127.0.0.1:*");
            node.allow(keys.publicKey);
            bound.set_value({node.address(), echoKeys.publicKey});
            while (!stop)
                if (auto message = node.receive()) node.send(message->peer, message->bytes);
        });
        const auto [address, key] = ready.get();
        peer = self.connect(address, key);
    }
    ~Endpoint() { stop = true; }
};

}
BENCH_GROUP(Control) { bench.config.sizes = {16, 1'024, 65'536, 1'048'576}; }

BENCH_WORK(Control, RoundTrip, Payload, "round trip of an N-byte message over loopback") {
    work.input(generate);
    work.check(same);
    work.reference("zmq");
}
BENCH_IMPLEMENTATION(Control, RoundTrip, "zmq", Zmq) {
    impl.output([](Zmq& d) { return d.out; });
    impl.measure([](Zmq& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        d.dealer.send(zmq::buffer(d.in.bytes), zmq::send_flags::none);
        zmq::message_t reply;
        while (!d.dealer.recv(reply, zmq::recv_flags::dontwait)) {}
        const auto* data = reply.data<std::byte>();
        d.out.bytes.assign(data, data + reply.size());
    });
}
BENCH_IMPLEMENTATION(Control, RoundTrip, "endpoint", Endpoint) {
    impl.output([](Endpoint& d) { return d.out; });
    impl.measure([](Endpoint& d, Run& run) {
        auto execute = run.trace().span(Phase::Execute);
        d.self.send(d.peer, d.in.bytes);
        std::optional<Control::Message> reply;
        while (!(reply = d.self.receive())) {}
        d.out.bytes = std::move(reply->bytes);
    });
}
int main(int argc, char** argv) { return Lattice::Benchmarks::main(argc, argv); }
