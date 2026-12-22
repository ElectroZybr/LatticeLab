#include <lattice-test/Tests.hpp>
// A dataset between two Endpoints in one process: the same Link, the fabric transport.
#include <algorithm>
#include <chrono>
#include <optional>
#include <transfer/Transfer.hpp>
#include <transfer-cpu/Storage.hpp>
#include <transfer/adapters/Fabric.hpp>

namespace {
using namespace Transfer;
using Status = Completion::Status;
constexpr DatasetId Dataset{7, 21};
constexpr DomainId Owner{1}, Remote{2}, Consumer{3};
constexpr std::uint64_t Bytes = 256;

class Inline : public ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

// Two nodes in one thread: the owner's side and the consumer's.
struct Nodes {
    ::Fabric::Token token = ::Fabric::Token::random();
    ::Fabric::Endpoint a, b;
    ::Fabric::Peer ownerPeer = a.expect(token), consumerPeer = b.connect(a.address(), token);
    Cpu::Provider ownerMemory{Owner}, consumerMemory{Consumer};
    Inline executor;
    Source source{Dataset, ownerMemory, {Bytes, 1, 1}, {.buffers = 3}};
    std::optional<Snapshot> published;

    Snapshot write(std::byte value, std::optional<ByteRange> only = std::nullopt) {
        auto next = source.write();
        REQUIRE(next.has_value(), "a free buffer");
        auto bytes = Cpu::map(next->lease());
        if (published) {
            auto previous = published->read();
            std::ranges::copy(Cpu::map(previous), bytes.begin());
        }
        const auto range = only.value_or(ByteRange{0, Bytes});
        std::fill_n(bytes.begin() + range.offset, range.size, value);
        published = next->publish(only && published ? Changes::since(published->stamp(), {range}) : Changes::full());
        return *published;
    }

    void serve(Transfer::Fabric::Publisher& publisher, Transfer::Fabric::Receiver& receiver, auto&& done) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        while (!done()) {
            REQUIRE(std::chrono::steady_clock::now() < until, "the transfer ended in time");
            a.serve();
            b.serve();
            publisher.serve();
            receiver.serve();
        }
    }
};

std::vector<std::byte> contents(const ReadLease& lease) {
    auto bytes = Cpu::map(lease);
    return {bytes.begin(), bytes.end()};
}

TransferJob full(const Snapshot& snapshot, StorageProviderAPI& provider) {
    const ByteRange all{0, snapshot.layout().bytes};
    return {snapshot, Candidate{snapshot, provider.allocate(snapshot.layout())}, TransferMode::Full,
            RangeSet{snapshot.layout().bytes, std::span{&all, 1}}};
}
}

TEST(Transfer_fabric_followsVersionsAndDeltas, Lattice::Fixture) {
    Nodes nodes;
    nodes.write(std::byte{1});
    Transfer::Fabric::Publisher publisher{nodes.source, nodes.ownerPeer, 1};
    Transfer::Fabric::Receiver receiver{Dataset, Remote, nodes.consumerPeer, 1};
    {
        Link link{receiver.source(), nodes.consumerMemory, receiver.transport(), nodes.executor};
        const auto arrived = [&](std::byte value, std::size_t at) {
            auto read = link.read();
            return read && contents(*read)[at] == value;
        };
        nodes.serve(publisher, receiver, [&] { return arrived(std::byte{1}, 0); });
        CHECK(link.stats().copiedBytes == Bytes, "the first version whole");

        const ByteRange changed{16, 8};
        nodes.write(std::byte{2}, changed);
        nodes.serve(publisher, receiver, [&] { return arrived(std::byte{2}, 16); });
        const auto got = contents(*link.read());
        CHECK(got[15] == std::byte{1} && got[16] == std::byte{2} && got[23] == std::byte{2} && got[24] == std::byte{1},
              "the rest of the data stays from the base");
        CHECK(link.stats().copiedBytes == Bytes + changed.size, "only the changed bytes went over");

        link.close();
        nodes.serve(publisher, receiver, [&] { return link.drain().status() != Status::Pending; });
    }
    receiver.close();
    nodes.serve(publisher, receiver, [&] { return receiver.transport().drain().status() == Status::Ready; });
}

TEST(Transfer_fabric_versionNoLongerKept, Lattice::Fixture) {
    Nodes nodes;
    nodes.write(std::byte{1});
    Transfer::Fabric::Publisher publisher{nodes.source, nodes.ownerPeer, 1, 1};
    Transfer::Fabric::Receiver receiver{Dataset, Remote, nodes.consumerPeer, 1};
    nodes.serve(publisher, receiver, [&] { return receiver.source().latest().has_value(); });
    const auto old = *receiver.source().latest();

    // The owner goes on and keeps only the newest: the old one cannot be read any more.
    nodes.write(std::byte{2});
    nodes.serve(publisher, receiver, [&] { return !(receiver.source().latest()->stamp() == old.stamp()); });
    auto gone = receiver.transport().start(full(old, nodes.consumerMemory));
    nodes.serve(publisher, receiver, [&] { return gone.completion().status() != Status::Pending; });
    CHECK(gone.completion().status() == Status::Failed, "a version not kept fails its request");

    auto fresh = receiver.transport().start(full(*receiver.source().latest(), nodes.consumerMemory));
    nodes.serve(publisher, receiver, [&] { return fresh.completion().status() != Status::Pending; });
    REQUIRE(fresh.completion().status() == Status::Ready, "the newest still arrives");
    CHECK(contents(fresh.result().read())[0] == std::byte{2}, "with its bytes");
}

TEST(Transfer_fabric_lostConnectionFails, Lattice::Fixture) {
    Nodes nodes;
    nodes.write(std::byte{1});
    Transfer::Fabric::Publisher publisher{nodes.source, nodes.ownerPeer, 1};
    Transfer::Fabric::Receiver receiver{Dataset, Remote, nodes.consumerPeer, 1};
    nodes.serve(publisher, receiver, [&] { return receiver.source().latest().has_value(); });

    auto lost = receiver.transport().start(full(*receiver.source().latest(), nodes.consumerMemory));
    nodes.ownerPeer.close();
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (lost.completion().status() == Status::Pending) {
        REQUIRE(std::chrono::steady_clock::now() < until, "the failure arrived in time");
        nodes.a.serve();
        nodes.b.serve();
        receiver.serve();
    }
    CHECK(lost.completion().status() == Status::Failed, "a lost connection fails the transfer");
    receiver.transport().close();
    CHECK(receiver.transport().drain().status() == Status::Ready, "and leaves nothing in flight");
}
