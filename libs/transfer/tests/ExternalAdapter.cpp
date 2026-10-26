#include <lattice-test/Tests.hpp>
// An out-of-library backend: only public contracts, no Transfer internals or CPU adapter.
#include <transfer/Transport.hpp>
#include <transfer/Executor.hpp>
#include <transfer/Source.hpp>
#include <transfer/Replica.hpp>
#include <Lattice/tools/Exception.hpp>
#include <algorithm>
#include <stdexcept>

namespace {
using namespace Transfer;
using Error = Lattice::Exception<TransportAPI>;
constexpr DatasetId Dataset{7, 11};
constexpr DomainId Host{1}, Remote{2};
template<class F>
void rejects(F f) {
    try {
        f();
    } catch (const Lattice::ExceptionBase&) { return; }
    throw std::runtime_error("Expected adapter contract rejection");
}
struct Memory final : StorageAPI {
    Memory(DomainId domain, Layout layout, int& alive) : StorageAPI(domain, layout), bytes(layout.bytes), alive(alive) {
        ++alive;
    }
    ~Memory() override { --alive; }
    std::vector<std::byte> bytes;
    int& alive;
};

class Provider final : public StorageProviderAPI {
public:
    Provider(DomainId domain, int& alive) : domain_(domain), alive_(alive) {}
    DomainId domain() const override { return domain_; }
    WriteLease allocate(Layout layout, const StorageRequirementsAPI* requirements = nullptr) override {
        if (requirements) throw Error("Unsupported native requirements");
        return WriteLease{std::make_unique<Memory>(domain_, layout, alive_)};
    }
    bool acceptsAlias(const StorageAPI& storage, const StorageRequirementsAPI* requirements = nullptr) const override {
        return !requirements && storage.domain() == domain_ && dynamic_cast<const Memory*>(&storage);
    }

private:
    DomainId domain_;
    int& alive_;
};

class ControlledTransport final : public TransportAPI, public ProgressAPI {
public:
    TransportSupport inspect(const TransferIntent& intent) const override {
        if (closed_ || !dynamic_cast<const Memory*>(&intent.source.storage()) ||
            !dynamic_cast<const Provider*>(&intent.destination) || intent.requirements)
            return {.rejection = "Unsupported resources or closed transport"};
        return {.full = true,
                .delta = true,
                .alias = intent.destination.acceptsAlias(intent.source.storage()),
                .rejection = {}};
    }
    Operation start(TransferJob job) override {
        if (closed_) throw Error("Transport closed");
        if (!dynamic_cast<const Memory*>(&job.source().storage()) ||
            !dynamic_cast<Memory*>(&job.destination().storage()))
            throw Error("Native storage mismatch");
        auto source = std::make_shared<OperationSource>(std::move(job));
        auto result = source->operation();
        pending_.push_back(std::move(source));
        return result;
    }
    void close() override {
        closed_ = true;
        if (pending_.empty()) drained_.succeed();
    }
    Completion drain() const override {
        if (!closed_) throw Error("Close transport before drain");
        return drained_.completion();
    }
    void progress() override {} // tests choose which native completion arrives next
    void complete(std::size_t index, bool fail = false) {
        auto operation = pending_.at(index);
        auto& job = operation->job();
        if (!fail && job.source().produced().status() == Completion::Status::Pending) return;
        // Remove before callbacks so an accepted operation is never completed twice.
        pending_.erase(pending_.begin() + index);
        try {
            if (fail || operation->cancelRequested()) throw Error("Native failure or acknowledged cancellation");
            auto read = job.source().read();
            const auto& from = dynamic_cast<const Memory&>(read.storage()).bytes;
            auto& to = dynamic_cast<Memory&>(job.destination().storage()).bytes;
            std::uint64_t prepared = 0;
            if (job.base()) {
                auto base = job.base()->read();
                to = dynamic_cast<const Memory&>(base.storage()).bytes;
                prepared = to.size();
            }
            for (auto range : job.ranges().ranges())
                std::copy_n(from.begin() + range.offset, range.size, to.begin() + range.offset);
            auto copied = job.ranges().bytes();
            operation->succeed({copied, copied, prepared});
        } catch (...) { operation->fail(std::current_exception()); }
        if (closed_ && pending_.empty()) drained_.succeed();
    }

private:
    bool closed_{};
    CompletionSource drained_;
    std::vector<std::shared_ptr<OperationSource>> pending_;
};

WriteLease filled(Provider& provider, std::byte value) {
    auto write = provider.allocate({16, 1, 9});
    std::ranges::fill(dynamic_cast<Memory&>(write.storage()).bytes, value);
    return write;
}
TransferJob full(const Snapshot& snapshot, Provider& destination) {
    const ByteRange range{0, snapshot.layout().bytes};
    return {snapshot, Candidate{snapshot, destination.allocate(snapshot.layout())}, TransferMode::Full,
            RangeSet{snapshot.layout().bytes, std::span{&range, 1}}};
}
}
TEST(Transfer_runAdapterContractTests, Lattice::Fixture) {
    int alive = 0;
    Provider host{Host, alive}, remote{Remote, alive};
    {
        Source source{Dataset};
        auto a = source.publish(filled(host, std::byte{1}));
        Candidate candidate{a, remote.allocate(a.layout())};
        auto& data = dynamic_cast<Memory&>(candidate.storage()).bytes;
        std::ranges::fill(data, std::byte{1});
        CompletionSource produced;
        auto placed = std::move(candidate).seal(produced.completion());
        REQUIRE((placed.stamp() == a.stamp() && placed.domain() == Remote), "Candidate preserves stamp across domains");
        rejects([&] { candidate.storage(); });
        rejects([&] { placed.read(); });
        produced.succeed();
        Replica replica{Dataset, Remote};
        replica.publish(placed);
        rejects([&] { Candidate invalid{a, remote.allocate({17, 1, 9})}; });
        ControlledTransport transport;
        REQUIRE((transport.inspect({a, host}).alias && !transport.inspect({a, remote}).alias),
                "Resource-specific alias support");
        auto op = transport.start(full(a, remote));
        rejects([&] { op.result(); });
        transport.complete(0);
        auto base = op.result();
        REQUIRE((base.stamp() == a.stamp() && op.stats().copiedBytes == 16), "External full transfer result");
        const ByteRange incomplete{0, 15};
        rejects([&] {
            TransferJob invalid{a, Candidate{a, remote.allocate(a.layout())}, TransferMode::Full,
                                RangeSet{16, std::span{&incomplete, 1}}};
        });
        auto write = filled(host, std::byte{1});
        dynamic_cast<Memory&>(write.storage()).bytes[5] = std::byte{7};
        auto b = source.publish(std::move(write), Changes::since(a.stamp(), {{5, 1}}));
        const ByteRange dirty{5, 1};
        rejects([&] {
            TransferJob invalid{b, Candidate{b, remote.allocate(b.layout())}, TransferMode::Delta,
                                RangeSet{16, std::span{&dirty, 1}}, a}; // base is in the wrong domain
        });
        auto delta = transport.start({b, Candidate{b, remote.allocate(b.layout())}, TransferMode::Delta,
                                      RangeSet{16, std::span{&dirty, 1}}, base});
        transport.complete(0);
        auto result = delta.result();
        auto read = result.read();
        const auto& content = dynamic_cast<const Memory&>(read.storage()).bytes;
        REQUIRE((content[5] == std::byte{7} && content[4] == std::byte{1}), "Delta preserves untouched bytes");
        REQUIRE((delta.stats().copiedBytes == 1 && delta.stats().preparedBytes == 16),
                "Base preparation accounted separately");
        auto first = transport.start(full(a, remote));
        auto second = transport.start(full(b, remote));
        transport.complete(1);
        replica.publish(second.result());
        transport.complete(0);
        REQUIRE((replica.publish(first.result()) == Replica::Result::Outdated),
                "Reordered external results don't roll back replica");
        REQUIRE((first.result().stamp() == a.stamp()), "Exact operation retains its older result");
        auto failed = transport.start(full(b, remote));
        transport.complete(0, true);
        rejects([&] { failed.result(); });
        REQUIRE((replica.tryRead()->stamp() == b.stamp()), "Transfer failure preserves last ready replica");
        CompletionSource producer;
        auto c = source.publish(filled(host, std::byte{3}), Changes::full(), producer.completion());
        auto pending = transport.start(full(c, remote));
        transport.complete(0);
        REQUIRE((pending.completion().status() == Completion::Status::Pending), "Producer dependency is not skipped");
        producer.succeed();
        pending.requestCancel();
        transport.close();
        REQUIRE((transport.drain().status() == Completion::Status::Pending),
                "Drain waits for native work after cancellation");
        rejects([&] { transport.start(full(c, remote)); });
        transport.complete(0);
        rejects([&] { pending.result(); });
        REQUIRE((transport.drain().status() == Completion::Status::Ready), "Drain completes after native quiescence");
    }
    REQUIRE((alive == 0), "External adapter releases all resources");
    {
        ControlledTransport transport;
        {
            Source source{Dataset};
            auto snapshot = source.publish(filled(host, std::byte{2}));
            auto discarded = transport.start(full(snapshot, remote));
        }
        REQUIRE((alive == 2), "Backend keeps both allocations after consumer and source disappear");
        transport.complete(0);
        REQUIRE((alive == 0), "Detached operation releases allocations only on physical completion");
        transport.close();
        transport.drain().requireReady();
    }
}
