#include <transfer/Transfer.hpp>
#include <transfercpu/Storage.hpp>
#include <Lattice/tools/Exception.hpp>
#include <algorithm>
#include <atomic>
#include <barrier>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

using namespace Transfer;
namespace {
constexpr DatasetId Dataset{1, 2};
constexpr DomainId Host{1};
void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
template<class F> void rejects(F&& f) {
    try { f(); } catch (const Lattice::ExceptionBase&) { return; }
    throw std::runtime_error("Expected a Transfer exception");
}
WriteLease bytes(std::size_t n = 16, unsigned char value = 0) {
    auto write = Cpu::allocate(Host, {n, 64, 1});
    std::ranges::fill(Cpu::map(write), std::byte{value});
    return write;
}
WriteLease changed(const Snapshot& base, std::span<const ByteRange> ranges, unsigned char value) {
    auto write = Cpu::allocate(base.domain(), base.layout());
    auto read = base.read();
    auto destination = Cpu::map(write);
    std::ranges::copy(Cpu::map(read), destination.begin());
    for (auto range : ranges)
        std::ranges::fill(destination.subspan(range.offset, range.size), std::byte{value});
    return write;
}
void ranges() {
    const ByteRange input[]{{10, 4}, {3, 5}, {8, 2}, {12, 4}, {16, 0}};
    RangeSet merged{16, input};
    check(merged.ranges().size() == 1 && merged.ranges()[0] == ByteRange{3, 13}, "Coalescing");
    check(merged.bytes() == 13, "Union byte count");
    const auto max = std::numeric_limits<std::uint64_t>::max();
    const ByteRange valid[]{{max - 1, 1}};
    check(RangeSet{max, valid}.bytes() == 1, "Max extent");
    rejects([&] { const ByteRange r[]{ {max - 1, 3} }; RangeSet bad{max, r}; });
    rejects([] { const ByteRange r[]{{17, 0}}; RangeSet bad{16, r}; });
    rejects([] { Layout{0, 3, 0}.validate(); });
    rejects([] { Layout{0, 0, 0}.validate(); });
    rejects([] { Source bad{{}}; });
    rejects([] { Replica bad{Dataset, {}}; });
    auto empty = Cpu::allocate(Host, {0});
    check(Cpu::map(empty).empty(), "Empty CPU allocation");
    auto aligned = bytes();
    check(reinterpret_cast<std::uintptr_t>(Cpu::map(aligned).data()) % 64 == 0, "CPU alignment");
}
void versions() {
    Source source{Dataset, 2};
    check(!source.latest(), "Initially no version");
    auto write = bytes(16, 7);
    auto a = source.publish(std::move(write));
    rejects([&] { Cpu::map(write); });
    auto old = a.read();
    const ByteRange bRanges[]{{2, 3}, {4, 4}}, cRanges[]{{12, 2}};
    auto b = source.publish(changed(a, bRanges, 8), Changes::since(a.stamp(), {{2, 3}, {4, 4}}));
    auto c = source.publish(changed(b, cRanges, 9), Changes::since(b.stamp(), {{12, 2}}));
    auto plan = source.changesSince(a.stamp(), c);
    check(!plan.full && plan.ranges.bytes() == 8 && plan.ranges.ranges().size() == 2, "Journal chain");
    check(Cpu::map(old)[0] == std::byte{7}, "Old reader remains immutable");
    check(a.stamp().version == Version{1, 1} && c.stamp().version == Version{1, 3}, "Versions");
    check(source.changesSince(c.stamp(), c).ranges.bytes() == 0, "Reuse needs no bytes");
    check(!source.changesSince(a.stamp(), b).full, "Pinned older target");
    auto d = source.publish(changed(c, {}, 0), Changes::since(c.stamp(), {}));
    check(source.changesSince(a.stamp(), d).full, "Evicted journal falls back to full");
    check(source.changesSince(d.stamp(), b).full, "Future base falls back to full");
    rejects([&] { source.publish(bytes(), Changes::since(b.stamp(), {{0, 1}})); });
    rejects([&] { source.publish(bytes(), Changes::since(d.stamp(), {{15, 2}})); });
    check(source.latest()->stamp() == d.stamp(), "Rejected publication doesn't change source");
    auto full = source.publish(bytes());
    check(source.changesSince(d.stamp(), full).full, "Full update breaks delta chain");
    auto resized = source.publish(bytes(32));
    check(resized.stamp().version == Version{2, 1}, "Layout starts new epoch");
    check(source.changesSince(full.stamp(), resized).full, "Epoch requires full");
    auto schema = source.publish(Cpu::allocate(Host, {32, 64, 2}));
    check(schema.stamp().version == Version{3, 1}, "Schema starts new epoch");
    Source foreign{{8, 9}};
    auto other = foreign.publish(bytes());
    rejects([&] { source.changesSince(full.stamp(), other); });
    check(source.changesSince(other.stamp(), schema).full, "Foreign base requires full");
    Source noJournal{Dataset, 0};
    auto first = noJournal.publish(bytes(0));
    auto second = noJournal.publish(bytes(0), Changes::since(first.stamp(), {}));
    check(noJournal.changesSince(first.stamp(), second).full, "Zero journal capacity");
}
void completions() {
    CompletionSource source;
    auto event = source.completion();
    rejects([&] { event.requireReady(); });
    unsigned calls = 0;
    auto removed = event.subscribe([&] { calls += 100; });
    removed.reset();
    auto subscription = event.subscribe([&] {
        check(event.status() == Completion::Status::Ready, "Callback outside lock");
        auto nested = event.subscribe([&] { ++calls; });
        ++calls;
    });
    auto throwing = event.subscribe([] { throw std::runtime_error("Observer failed"); });
    auto after = event.subscribe([&] { ++calls; });
    check(source.succeed() && !source.succeed(), "Resolve once");
    check(calls == 3 && event.observerError(), "Failure of one observer doesn't suppress others");
    event.requireReady();
    auto immediate = event.subscribe([&] { ++calls; });
    check(calls == 4, "Subscribe after completion");
    auto owner = std::make_unique<CompletionSource>();
    auto ownedEvent = owner->completion();
    auto destroyOwner = ownedEvent.subscribe([&] { owner.reset(); });
    auto nextObserver = ownedEvent.subscribe([&] { ++calls; });
    owner->succeed();
    check(!owner && calls == 5, "Callback can destroy producer without invalidating notification");
    auto abandoned = [] { CompletionSource producer; return producer.completion(); }();
    check(abandoned.status() == Completion::Status::Failed, "Abandoned producer fails");
    rejects([&] { abandoned.requireReady(); });
    CompletionSource failed;
    rejects([&] { failed.fail({}); });
    failed.fail(std::make_exception_ptr(std::runtime_error("Backend failed")));
    try { failed.completion().requireReady(); throw std::logic_error("Missing backend failure"); }
    catch (const std::runtime_error& error) { check(std::string(error.what()) == "Backend failed", "Failure preserved"); }

    // Exercise registration vs resolution without timing assumptions.
    for (int iteration = 0; iteration != 100; ++iteration) {
        CompletionSource producer;
        auto done = producer.completion();
        std::barrier start{2};
        std::atomic<int> count{};
        std::thread worker([&] { start.arrive_and_wait(); producer.succeed(); });
        start.arrive_and_wait();
        auto token = done.subscribe([&] { ++count; });
        worker.join();
        check(count == 1, "No lost or duplicate completion callback");
    }
    CompletionSource cancelling;
    auto cancelEvent = cancelling.completion();
    std::barrier rendezvous{2};
    auto first = cancelEvent.subscribe([&] {
        rendezvous.arrive_and_wait();
        rendezvous.arrive_and_wait();
    });
    unsigned cancelledCalls = 0;
    auto second = cancelEvent.subscribe([&] { ++cancelledCalls; });
    std::thread finisher([&] { cancelling.succeed(); });
    rendezvous.arrive_and_wait();
    second.reset(); // completion is already Ready, but this callback is not claimed yet
    rendezvous.arrive_and_wait();
    finisher.join();
    check(cancelledCalls == 0, "Cancel an unclaimed callback during notification");
}
struct TrackedStorage : StorageAPI {
    explicit TrackedStorage(int& destroyed) : StorageAPI(Host, {8}), destroyed(destroyed) {}
    ~TrackedStorage() override { ++destroyed; }
    int& destroyed;
};
void pins() {
    int destroyed = 0;
    CompletionSource consumed;
    {
        Source source{Dataset};
        auto snapshot = source.publish(WriteLease{std::make_unique<TrackedStorage>(destroyed)});
        auto read = snapshot.read();
        read.releaseAfter(consumed.completion());
        rejects([&] { read.storage(); });
    }
    check(destroyed == 0, "Consumer completion retains allocation");
    consumed.succeed();
    check(destroyed == 1, "Consumer completion releases allocation");
    CompletionSource produced;
    {
        Source source{Dataset};
        auto snapshot = source.publish(WriteLease{std::make_unique<TrackedStorage>(destroyed)},
                                       Changes::full(), produced.completion());
        rejects([&] { snapshot.read(); });
    }
    check(destroyed == 1, "Producer retains allocation after source destruction");
    produced.succeed();
    check(destroyed == 2, "Producer completion releases allocation");
    {
        CompletionSource abandoned;
        Source source{Dataset};
        auto snapshot = source.publish(WriteLease{std::make_unique<TrackedStorage>(destroyed)});
        auto read = snapshot.read();
        read.releaseAfter(abandoned.completion());
    }
    check(destroyed == 3, "Abandoned completion doesn't leak pins");
}
void replicas() {
    Source source{Dataset};
    Replica replica{Dataset, Host};
    check(!replica.tryRead(), "Empty replica");
    auto a = source.publish(bytes(16, 1));
    check(replica.publish(a) == Replica::Result::Published, "Publish initial ready snapshot");
    auto held = replica.tryRead();
    CompletionSource produced;
    auto b = source.publish(bytes(16, 2), Changes::full(), produced.completion());
    check(replica.publish(b) == Replica::Result::NotReady, "Pending candidate stays invisible");
    check(replica.tryRead()->stamp() == a.stamp(), "Last ready snapshot stays visible");
    rejects([&] { source.publish(bytes(), Changes::since(b.stamp(), {})); });
    auto c = source.publish(bytes(16, 3));
    check(replica.publish(c) == Replica::Result::Published, "New ready version supersedes pending");
    produced.succeed();
    check(replica.publish(b) == Replica::Result::Outdated, "Late old completion cannot roll back replica");
    check(replica.publish(c) == Replica::Result::Unchanged, "Same version reused");
    check(Cpu::map(*held)[0] == std::byte{1}, "Reader retains older replica");
    CompletionSource failed;
    auto d = source.publish(bytes(), Changes::full(), failed.completion());
    failed.fail(std::make_exception_ptr(Lattice::Exception<Source>("Producer failed")));
    rejects([&] { replica.publish(d); });
    check(replica.tryRead()->stamp() == c.stamp(), "Failure preserves last ready version");
    Replica wrongDomain{Dataset, {2}};
    rejects([&] { wrongDomain.publish(c); });
    Replica wrongDataset{{1, 3}, Host};
    rejects([&] { wrongDataset.publish(c); });

    std::atomic<bool> valid{true};
    std::barrier start{5};
    std::vector<std::thread> readers;
    for (int i = 0; i != 4; ++i) readers.emplace_back([&] {
        start.arrive_and_wait();
        for (int j = 0; j != 500; ++j) {
            auto read = replica.tryRead();
            auto data = Cpu::map(*read);
            if (!std::ranges::all_of(data, [&](auto b) { return b == data.front(); })) valid = false;
        }
    });
    start.arrive_and_wait();
    for (int i = 0; i != 100; ++i) replica.publish(source.publish(bytes(16, static_cast<unsigned char>(i))));
    for (auto& reader : readers) reader.join();
    check(valid, "Concurrent readers see whole immutable versions");
}
}
int main() {
    try {
        ranges(); versions(); completions(); pins(); replicas();
        std::cout << "Transfer.tests: all checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << "Transfer.tests: " << error.what() << '\n';
        return 1;
    }
}
