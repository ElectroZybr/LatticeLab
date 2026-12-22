#include <lattice-test/Tests.hpp>
// A Route between two nodes: both halves on two Endpoints in one thread, a device on each end.
#include <chrono>
#include <cmath>
#include <nodes/Carry.hpp>
#include <transfer-cpu/Domain.hpp>

namespace {
using Status = Async::Completion::Status;

struct Ends : Lattice::Fixture {
    Fabric::Token token = Fabric::Token::random();
    Fabric::Endpoint a, b;
    std::shared_ptr<Fabric::Peer> owner = std::make_shared<Fabric::Peer>(a.expect(token));
    std::shared_ptr<Fabric::Peer> consumer = std::make_shared<Fabric::Peer>(b.connect(a.address(), token));
    Nodes::InlineExecutor executor;
    Transfer::Cpu::Domain here{Transfer::DomainId{10}, executor}, there{Transfer::DomainId{11}, executor};

    void serve(Nodes::Carry& carry, Nodes::PullSink& sink, auto&& done) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        while (!done()) {
            REQUIRE(std::chrono::steady_clock::now() < until, "it ended in time");
            a.serve();
            b.serve();
            carry.serve();
            sink.serve();
        }
    }
};

std::byte pattern(std::size_t index, int version) { return std::byte(index * 31 + version); }
}

TEST(Nodes_carryReachesTheDeviceOfTheOtherNode, Ends) {
    constexpr std::uint64_t Bytes = 1 << 20;
    Nodes::PullSink sink{"owner", fixture.consumer, 5, &fixture.there};
    {
        Nodes::Carry carry{fixture.owner, 5, Bytes, &fixture.here};
        for (int version = 1; version <= 2; ++version) {
            carry.send([&](std::size_t index) { return pattern(index, version); });
            fixture.serve(carry, sink, [&] { return carry.arrived(); });
            const auto legs = carry.finish();
            CHECK(legs.total > 0 && std::abs(legs.down + legs.network + legs.up - legs.total) < 1e-9,
                  "the legs add up to the whole way");
            const auto read = sink.read();
            REQUIRE(read.has_value() && read->storage().domain() == Transfer::DomainId{11}, "on that device");
            const auto bytes = Transfer::Cpu::map(*read);
            bool same = bytes.size() == Bytes;
            for (std::size_t i = 0; same && i < bytes.size(); ++i) same = bytes[i] == pattern(i, version);
            CHECK(same, "with its bytes, through both devices and the network");
        }
    }
    sink.stop();
    Nodes::Carry idle{fixture.owner, 6, 64, nullptr};
    fixture.serve(idle, sink, [&] { return sink.finished(); });
}

TEST(Nodes_carryFromHostMemory, Ends) {
    Nodes::PullSink sink{"owner", fixture.consumer, 7};
    Nodes::Carry carry{fixture.owner, 7, 4096, nullptr};
    carry.send([](std::size_t index) { return pattern(index, 3); });
    fixture.serve(carry, sink, [&] { return carry.arrived(); });
    carry.finish();
    CHECK(Transfer::Cpu::map(*sink.read())[100] == pattern(100, 3), "straight from host memory to host memory");
}
