#include <lattice-test/Tests.hpp>
#include <transfer/Gate.hpp>
#include <transfer/Input.hpp>
#include <transfer/Transfer.hpp>
#include <transfer-cpu/Domain.hpp>
#include <transfer-cpu/Storage.hpp>
#include <transfer-cpu/Transport.hpp>
#include <lattice-tools/Exception.hpp>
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
template<class F>
void rejects(F&& f) {
    try {
        f();
    } catch (const Lattice::ExceptionBase&) { return; }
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
    for (auto range : ranges) std::ranges::fill(destination.subspan(range.offset, range.size), std::byte{value});
    return write;
}
TEST(Transfer_ranges, Lattice::Fixture) {
    const ByteRange input[]{{10, 4}, {3, 5}, {8, 2}, {12, 4}, {16, 0}};
    RangeSet merged{16, input};
    REQUIRE((merged.ranges().size() == 1 && merged.ranges()[0] == ByteRange{3, 13}), "Coalescing");
    REQUIRE((merged.bytes() == 13), "Union byte count");
    const auto max = std::numeric_limits<std::uint64_t>::max();
    const ByteRange valid[]{{max - 1, 1}};
    REQUIRE((RangeSet{max, valid}.bytes() == 1), "Max extent");
    rejects([&] {
        const ByteRange r[]{{max - 1, 3}};
        RangeSet bad{max, r};
    });
    rejects([] {
        const ByteRange r[]{{17, 0}};
        RangeSet bad{16, r};
    });
    rejects([] { Layout{0, 3, 0}.validate(); });
    rejects([] { Layout{0, 0, 0}.validate(); });
    rejects([] { Source bad{{}}; });
    rejects([] { Replica bad{Dataset, {}}; });
    auto empty = Cpu::allocate(Host, {0});
    REQUIRE((Cpu::map(empty).empty()), "Empty CPU allocation");
    auto aligned = bytes();
    REQUIRE((reinterpret_cast<std::uintptr_t>(Cpu::map(aligned).data()) % 64 == 0), "CPU alignment");
    Cpu::Provider provider{Host};
    auto provided = provider.allocate({16, 64, 1});
    REQUIRE((provider.acceptsAlias(provided.storage())), "CPU provider recognizes compatible resource");
    Cpu::Provider other{{2}};
    REQUIRE((!other.acceptsAlias(provided.storage())), "CPU provider checks domain identity");
    struct Unsupported : StorageRequirementsAPI {
    } requirements;
    rejects([&] { provider.allocate({16}, &requirements); });
    REQUIRE((!provider.acceptsAlias(provided.storage(), &requirements)), "Unknown native requirements aren't ignored");
}
TEST(Transfer_versions, Lattice::Fixture) {
    Source source{Dataset, 2};
    REQUIRE((!source.latest()), "Initially no version");
    auto write = bytes(16, 7);
    auto a = source.publish(std::move(write));
    rejects([&] { Cpu::map(write); });
    auto old = a.read();
    const ByteRange bRanges[]{{2, 3}, {4, 4}}, cRanges[]{{12, 2}};
    auto b = source.publish(changed(a, bRanges, 8), Changes::since(a.stamp(), {{2, 3}, {4, 4}}));
    auto c = source.publish(changed(b, cRanges, 9), Changes::since(b.stamp(), {{12, 2}}));
    auto plan = source.changesSince(a.stamp(), c);
    REQUIRE((!plan.full && plan.ranges.bytes() == 8 && plan.ranges.ranges().size() == 2), "Journal chain");
    REQUIRE((Cpu::map(old)[0] == std::byte{7}), "Old reader remains immutable");
    REQUIRE((a.stamp().version == Version{1, 1} && c.stamp().version == Version{1, 3}), "Versions");
    REQUIRE((source.changesSince(c.stamp(), c).ranges.bytes() == 0), "Reuse needs no bytes");
    REQUIRE((!source.changesSince(a.stamp(), b).full), "Pinned older target");
    auto d = source.publish(changed(c, {}, 0), Changes::since(c.stamp(), {}));
    REQUIRE((source.changesSince(a.stamp(), d).full), "Evicted journal falls back to full");
    REQUIRE((source.changesSince(d.stamp(), b).full), "Future base falls back to full");
    rejects([&] { source.publish(bytes(), Changes::since(b.stamp(), {{0, 1}})); });
    rejects([&] { source.publish(bytes(), Changes::since(d.stamp(), {{15, 2}})); });
    REQUIRE((source.latest()->stamp() == d.stamp()), "Rejected publication doesn't change source");
    auto full = source.publish(bytes());
    REQUIRE((source.changesSince(d.stamp(), full).full), "Full update breaks delta chain");
    auto resized = source.publish(bytes(32));
    REQUIRE((resized.stamp().version == Version{2, 1}), "Layout starts new epoch");
    REQUIRE((source.changesSince(full.stamp(), resized).full), "Epoch requires full");
    auto schema = source.publish(Cpu::allocate(Host, {32, 64, 2}));
    REQUIRE((schema.stamp().version == Version{3, 1}), "Schema starts new epoch");
    Source foreign{{8, 9}};
    auto other = foreign.publish(bytes());
    rejects([&] { source.changesSince(full.stamp(), other); });
    REQUIRE((source.changesSince(other.stamp(), schema).full), "Foreign base requires full");
    Source noJournal{Dataset, 0};
    auto first = noJournal.publish(bytes(0));
    auto second = noJournal.publish(bytes(0), Changes::since(first.stamp(), {}));
    REQUIRE((noJournal.changesSince(first.stamp(), second).full), "Zero journal capacity");
}
TEST(Transfer_completions, Lattice::Fixture) {
    CompletionSource source;
    auto event = source.completion();
    rejects([&] { event.requireReady(); });
    unsigned calls = 0;
    auto removed = event.subscribe([&] { calls += 100; });
    removed.reset();
    auto subscription = event.subscribe([&] {
        REQUIRE((event.status() == Completion::Status::Ready), "Callback outside lock");
        auto nested = event.subscribe([&] { ++calls; });
        ++calls;
    });
    auto throwing = event.subscribe([] { throw std::runtime_error("Observer failed"); });
    auto after = event.subscribe([&] { ++calls; });
    REQUIRE((source.succeed() && !source.succeed()), "Resolve once");
    REQUIRE((calls == 3 && event.observerError()), "Failure of one observer doesn't suppress others");
    event.requireReady();
    auto immediate = event.subscribe([&] { ++calls; });
    REQUIRE((calls == 4), "Subscribe after completion");
    auto owner = std::make_unique<CompletionSource>();
    auto ownedEvent = owner->completion();
    auto destroyOwner = ownedEvent.subscribe([&] { owner.reset(); });
    auto nextObserver = ownedEvent.subscribe([&] { ++calls; });
    owner->succeed();
    REQUIRE((!owner && calls == 5), "Callback can destroy producer without invalidating notification");
    auto abandoned = [] {
        CompletionSource producer;
        return producer.completion();
    }();
    REQUIRE((abandoned.status() == Completion::Status::Failed), "Abandoned producer fails");
    rejects([&] { abandoned.requireReady(); });
    CompletionSource failed;
    rejects([&] { failed.fail({}); });
    failed.fail(std::make_exception_ptr(std::runtime_error("Backend failed")));
    try {
        failed.completion().requireReady();
        throw std::logic_error("Missing backend failure");
    } catch (const std::runtime_error& error) {
        REQUIRE((std::string(error.what()) == "Backend failed"), "Failure preserved");
    }

    // Exercise registration vs resolution without timing assumptions.
    for (int iteration = 0; iteration != 100; ++iteration) {
        CompletionSource producer;
        auto done = producer.completion();
        std::barrier start{2};
        std::atomic<int> count{};
        std::thread worker([&] {
            start.arrive_and_wait();
            producer.succeed();
        });
        start.arrive_and_wait();
        auto token = done.subscribe([&] { ++count; });
        worker.join();
        REQUIRE((count == 1), "No lost or duplicate completion callback");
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
    REQUIRE((cancelledCalls == 0), "Cancel an unclaimed callback during notification");
}
struct TrackedStorage : StorageAPI {
    explicit TrackedStorage(int& destroyed) : StorageAPI(Host, {8}), destroyed(destroyed) {}
    ~TrackedStorage() override { ++destroyed; }
    int& destroyed;
};

TEST(Transfer_pins, Lattice::Fixture) {
    int destroyed = 0;
    CompletionSource consumed;
    {
        Source source{Dataset};
        auto snapshot = source.publish(WriteLease{std::make_unique<TrackedStorage>(destroyed)});
        auto read = snapshot.read();
        read.releaseAfter(consumed.completion());
        rejects([&] { read.storage(); });
    }
    REQUIRE((destroyed == 0), "Consumer completion retains allocation");
    consumed.succeed();
    REQUIRE((destroyed == 1), "Consumer completion releases allocation");
    CompletionSource produced;
    {
        Source source{Dataset};
        auto snapshot = source.publish(WriteLease{std::make_unique<TrackedStorage>(destroyed)}, Changes::full(),
                                       produced.completion());
        rejects([&] { snapshot.read(); });
    }
    REQUIRE((destroyed == 1), "Producer retains allocation after source destruction");
    produced.succeed();
    REQUIRE((destroyed == 2), "Producer completion releases allocation");
    {
        CompletionSource abandoned;
        Source source{Dataset};
        auto snapshot = source.publish(WriteLease{std::make_unique<TrackedStorage>(destroyed)});
        auto read = snapshot.read();
        read.releaseAfter(abandoned.completion());
    }
    REQUIRE((destroyed == 3), "Abandoned completion doesn't leak pins");
}
TEST(Transfer_replicas, Lattice::Fixture) {
    Source source{Dataset};
    Replica replica{Dataset, Host};
    REQUIRE((!replica.read()), "Empty replica");
    auto a = source.publish(bytes(16, 1));
    REQUIRE((replica.publish(a) == Replica::Result::Published), "Publish initial ready snapshot");
    auto held = replica.read();
    CompletionSource produced;
    auto b = source.publish(bytes(16, 2), Changes::full(), produced.completion());
    REQUIRE((replica.publish(b) == Replica::Result::NotReady), "Pending candidate stays invisible");
    REQUIRE((replica.read()->stamp() == a.stamp()), "Last ready snapshot stays visible");
    rejects([&] { source.publish(bytes(), Changes::since(b.stamp(), {})); });
    auto c = source.publish(bytes(16, 3));
    REQUIRE((replica.publish(c) == Replica::Result::Published), "New ready version supersedes pending");
    produced.succeed();
    REQUIRE((replica.publish(b) == Replica::Result::Outdated), "Late old completion cannot roll back replica");
    REQUIRE((replica.publish(c) == Replica::Result::Unchanged), "Same version reused");
    REQUIRE((Cpu::map(*held)[0] == std::byte{1}), "Reader retains older replica");
    CompletionSource failed;
    auto d = source.publish(bytes(), Changes::full(), failed.completion());
    failed.fail(std::make_exception_ptr(Lattice::Exception<Source>("Producer failed")));
    rejects([&] { replica.publish(d); });
    REQUIRE((replica.read()->stamp() == c.stamp()), "Failure preserves last ready version");
    Replica wrongDomain{Dataset, {2}};
    rejects([&] { wrongDomain.publish(c); });
    Replica wrongDataset{{1, 3}, Host};
    rejects([&] { wrongDataset.publish(c); });

    std::atomic<bool> valid{true};
    std::barrier start{5};
    std::vector<std::thread> readers;
    for (int i = 0; i != 4; ++i)
        readers.emplace_back([&] {
            start.arrive_and_wait();
            for (int j = 0; j != 500; ++j) {
                auto read = replica.read();
                auto data = Cpu::map(*read);
                if (!std::ranges::all_of(data, [&](auto b) { return b == data.front(); })) valid = false;
            }
        });
    start.arrive_and_wait();
    for (int i = 0; i != 100; ++i) replica.publish(source.publish(bytes(16, static_cast<unsigned char>(i))));
    for (auto& reader : readers) reader.join();
    REQUIRE((valid), "Concurrent readers see whole immutable versions");
}
TEST(Transfer_cpuWatchedCopySplitsAcrossChunks, Lattice::Fixture) {
    constexpr std::size_t Size = (std::size_t{130} << 20) + 3;
    auto write = Cpu::allocate(Host, {Size, 64, 1});
    auto data = Cpu::map(write);
    for (std::size_t i = 0; i != Size; ++i) data[i] = std::byte(i * 7 + i / 251);
    Source source{Dataset};
    const auto snapshot = source.publish(std::move(write));
    Cpu::Provider destination{Host};
    Cpu::Transport transport;
    const ByteRange ranges[]{{0, Size}}; // crosses 64 MiB chunk borders, ends inside a chunk
    auto copy = [&](const Async::ProgressInterest& interest) {
        auto candidate = destination.allocate(snapshot.layout());
        auto operation = transport.start({snapshot,
                                          Candidate{snapshot, std::move(candidate)},
                                          TransferMode::Full,
                                          RangeSet{Size, std::span{ranges}},
                                          {},
                                          {},
                                          interest});
        return operation;
    };
    Async::ProgressInterest interest;
    REQUIRE(!interest.watched());
    auto watch = interest.watch();
    auto moved = std::move(watch);
    REQUIRE((interest.watched()), "a moved watch still holds interest");
    auto watched = copy(interest);
    moved.reset();
    REQUIRE((!interest.watched()), "interest ends with the last watch");
    auto plain = copy(interest);
    const auto progress = watched.progress();
    REQUIRE((progress.phase == "done" && progress.done == progress.total &&
             progress.total == RangeSet{Size, std::span{ranges}}.bytes()),
            "a finished copy reports all its bytes");
    auto a = watched.result().read(), b = plain.result().read();
    REQUIRE((std::ranges::equal(Cpu::map(a), data) && std::ranges::equal(Cpu::map(b), data)),
            "split and whole copies write the source bytes");
    transport.close();
}
class InlineExecutor final : public ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        task();
        return true;
    }
};

Snapshot versionOf(Versions& versions, Cpu::Domain& domain, std::byte value) {
    auto write = versions.write(domain);
    std::ranges::fill(Cpu::map(*write), value);
    return versions.publish(std::move(*write));
}

// A version lives where it was written; another domain gets exactly the one it asked for,
// and versions nobody asked for go nowhere.
TEST(Transfer_versions_move_only_the_requested_version, Lattice::Fixture) {
    InlineExecutor executor;
    Cpu::Domain host{Host, executor}, other{DomainId{9}, executor};
    Versions positions{Dataset, {64}};
    const auto first = versionOf(positions, host, std::byte{1});
    const auto second = versionOf(positions, host, std::byte{2});
    const auto here = positions.read(first, host);
    REQUIRE((here.completion().status() == Completion::Status::Ready && here.read().stamp() == first.stamp() &&
             positions.stats().copiedBytes == 0),
            "read where written: no copy");
    const auto there = positions.read(first, other);
    there.completion().requireReady();
    const auto lease = there.read();
    REQUIRE((lease.stamp() == first.stamp() && lease.storage().domain() == DomainId{9} &&
             std::ranges::all_of(Cpu::map(lease), [](std::byte b) { return b == std::byte{1}; })),
            "the older version, though a newer one exists");
    REQUIRE((positions.stats().copiedBytes == 64), "the newer version was not carried along");
    const auto later = positions.read(second, other);
    later.completion().requireReady();
    REQUIRE((later.read().stamp() == second.stamp() && positions.stats().copiedBytes == 128));
    positions.close();
    REQUIRE((positions.idle()));
}

TEST(Transfer_versions_placeAndResidentCache, Lattice::Fixture) {
    InlineExecutor executor;
    Cpu::Domain host{Host, executor}, other{DomainId{9}, executor};
    Versions field{Dataset, {64}, {.buffers = 2}};
    const auto v1 = versionOf(field, host, std::byte{3});
    REQUIRE(field.resident(v1, host), "writer domain always holds its published snapshot");
    REQUIRE(!field.resident(v1, other), "other domain has no resident copy yet");
    REQUIRE(!field.find(v1, other).has_value());

    {
        auto write = field.write(other);
        REQUIRE(write.has_value());
        std::ranges::copy(Cpu::map(v1.read()), Cpu::map(*write).begin());
        const auto placed1 = field.place(v1, std::move(*write));
        REQUIRE(placed1.stamp() == v1.stamp());
        REQUIRE(placed1.domain() == DomainId{9});
        REQUIRE(field.resident(v1, other));
        const auto found = field.find(v1, other);
        REQUIRE((found && found->stamp() == v1.stamp() && found->domain() == DomainId{9}));
        const auto cachedDelivery = field.read(v1, other);
        REQUIRE((cachedDelivery.completion().status() == Completion::Status::Ready &&
                 cachedDelivery.read().stamp() == v1.stamp() && field.stats().copiedBytes == 0),
                "read() uses placed resident copy with zero extra copies");
    }

    const auto v2 = versionOf(field, host, std::byte{4});
    REQUIRE(!field.resident(v2, other), "stale cached copy for v1 must not satisfy v2");
    auto write2 = field.write(other);
    REQUIRE(write2.has_value());
    std::ranges::copy(Cpu::map(v2.read()), Cpu::map(*write2).begin());
    const auto placed2 = field.place(v2, std::move(*write2));
    REQUIRE((field.resident(v2, other) && !field.resident(v1, other)));

    // Old buffer from placed1 was released back to pool when placed2 replaced it; another write succeeds.
    auto write3 = field.write(other);
    REQUIRE(write3.has_value(), "replaced cached snapshot returned its buffer to the pool");
    (void)placed2;
    write3.reset();

    field.relayout({128});
    REQUIRE(!field.resident(v2, other), "relayout invalidates cached domain copies");
    field.close();
    REQUIRE(field.idle());
}

TEST(Transfer_gate_commits_without_copy, Lattice::Fixture) {
    InlineExecutor executor;
    Cpu::Domain host{Host, executor}, other{DomainId{9}, executor};
    Versions versions{Dataset, {64}, {.buffers = 4}};
    Gate gate{versions.source()};
    Input input{gate, other};
    size_t notified = 0;
    auto sub = gate.subscribe([&] { ++notified; });

    const auto v1 = versionOf(versions, host, std::byte{1});
    REQUIRE(!gate.latest() && !input.read() && notified == 0, "uncommitted upstream version stays hidden");
    const auto v1Ptr = Cpu::map(v1.read()).data();

    gate.commit();
    REQUIRE((notified == 1 && gate.latest() && gate.latest()->stamp() == v1.stamp()));
    REQUIRE(Cpu::map(gate.latest()->read()).data() == v1Ptr, "gate exposes the upstream buffer without copying");
    other.serve();
    REQUIRE((input.read() && input.read()->stamp() == v1.stamp()));

    gate.commit();
    REQUIRE(notified == 1, "committing the same stamp does not re-notify");

    const auto v2 = versionOf(versions, host, std::byte{2});
    other.serve();
    REQUIRE(input.read()->stamp() == v1.stamp(), "working version between commits stays hidden");

    gate.commit();
    other.serve();
    REQUIRE((notified == 2 && input.read()->stamp() == v2.stamp()));
    REQUIRE(std::ranges::all_of(Cpu::map(*input.read()), [](std::byte b) { return b == std::byte{2}; }));

    input.close();
    gate.close();
    REQUIRE((gate.isClosed() && !gate.latest() && notified == 3 && input.idle()));
    versions.close();
    REQUIRE(versions.idle());
}

TEST(Transfer_versions_single_buffer_and_close, Lattice::Fixture) {
    InlineExecutor executor;
    Cpu::Domain host{Host, executor};
    Versions values{Dataset, {64}, {.buffers = 1}};
    REQUIRE(values.source().bufferCapacity() == 1);

    auto read = versionOf(values, host, std::byte{7}).read();
    Async::CompletionSource consumed;
    read.releaseAfter(consumed.completion());
    REQUIRE(!values.write(host).has_value(), "single buffer pinned by consumer");
    auto writable = values.whenWritable(host);
    REQUIRE(writable.status() == Completion::Status::Pending);

    consumed.succeed();
    REQUIRE(writable.status() == Completion::Status::Ready);
    auto reused = values.write(host);
    REQUIRE(reused.has_value(), "retireLatest releases the cached snapshot for a 1-buffer pool");
    REQUIRE(values.poolStats(host).allocations == 1);
    values.publish(std::move(*reused));

    values.close();
    REQUIRE(!values.write(host).has_value(), "closed versions reject new writes");
    REQUIRE(values.idle());
}

TEST(Transfer_versions_retire_only_matching_domain, Lattice::Fixture) {
    InlineExecutor executor;
    Cpu::Domain host{Host, executor}, other{DomainId{9}, executor};
    Versions values{Dataset, {64}, {.buffers = 1}};

    auto pinned = values.write(other);
    REQUIRE(pinned.has_value(), "other domain acquires its single buffer");
    const auto v1 = versionOf(values, host, std::byte{5});
    REQUIRE((values.source().latest() && values.source().latest()->stamp() == v1.stamp()));

    REQUIRE(!values.write(other).has_value(), "other domain pool is still full");
    REQUIRE((values.source().latest() && values.source().latest()->stamp() == v1.stamp()),
            "backpressure on other domain must not retire host's latest snapshot");

    pinned.reset();
    values.close();
    REQUIRE(values.idle());
}

TEST(Transfer_versions_acquire_in_place, Lattice::Fixture) {
    InlineExecutor executor;
    Cpu::Domain host{Host, executor}, other{DomainId{9}, executor};
    Versions values{Dataset, {64}, {.buffers = 1}};

    std::optional<Snapshot> v1 = versionOf(values, host, std::byte{7});
    const auto* origStorage = &v1->storage();

    // (a) External ReadLease prevents in-place reuse and leaves version/latest intact.
    {
        auto reader = v1->read();
        REQUIRE(!values.acquireInPlace(v1, host).has_value(), "pinned by ReadLease");
        REQUIRE(v1.has_value());
        REQUIRE((values.source().latest() && values.source().latest()->stamp() == reader.stamp()));
    }

    // (b) Wrong domain and pending snapshot are rejected.
    REQUIRE(!values.acquireInPlace(v1, other).has_value(), "wrong domain");
    {
        Async::CompletionSource pending;
        auto write = values.acquireInPlace(v1, host);
        REQUIRE(write.has_value(), "exclusive ready snapshot acquired in place");
        REQUIRE(&write->storage() == origStorage, "same underlying storage reused");
        REQUIRE(Cpu::map(*write)[0] == std::byte{7}, "existing contents preserved");
        Cpu::map(*write)[0] = std::byte{9};
        v1 = values.publish(std::move(*write), pending.completion());
        REQUIRE(!values.acquireInPlace(v1, host).has_value(), "pending snapshot rejected");
        pending.succeed();
    }

    // (c) After pending completes, in-place reuse works again with updated contents.
    auto write2 = values.acquireInPlace(v1, host);
    REQUIRE(write2.has_value(), "completed snapshot acquired in place");
    REQUIRE((&write2->storage() == origStorage && Cpu::map(*write2)[0] == std::byte{9}));
    REQUIRE(values.poolStats(host).allocations == 1);
    values.publish(std::move(*write2));

    values.close();
    REQUIRE(values.idle());
}

TEST(Transfer_versions_set_limits, Lattice::Fixture) {
    InlineExecutor executor;
    Cpu::Domain host{Host, executor};
    Versions values{Dataset, {64}, {.buffers = 3}};

    auto w1 = values.write(host);
    auto w2 = values.write(host);
    auto w3 = values.write(host);
    REQUIRE((w1 && w2 && w3 && !values.write(host)));
    REQUIRE(values.totalPoolStats().allocated == 3);

    // Raising limit wakes waiters and allows additional allocation.
    auto avail = values.whenWritable(host);
    REQUIRE(avail.status() == Completion::Status::Pending);
    values.setLimits({.buffers = 4});
    REQUIRE((avail.status() == Completion::Status::Ready && values.limits().buffers == 4));
    auto w4 = values.write(host);
    REQUIRE((w4 && values.totalPoolStats().allocated == 4));

    // Lowering limit frees surplus buffers as leases return (and immediately for idle buffers).
    w4.reset();
    values.setLimits({.buffers = 2});
    REQUIRE(values.totalPoolStats().allocated == 3);
    w3.reset();
    REQUIRE((values.totalPoolStats().allocated == 2 && values.totalPoolStats().free == 0));
    w2.reset();
    w1.reset();
    REQUIRE((values.totalPoolStats().allocated == 2 && values.totalPoolStats().free == 2));

    // trimCache evicts stale cross-domain copies while keeping copies of the current latest version.
    Cpu::Domain remote{DomainId{9}, executor};
    {
        const auto s1 = versionOf(values, host, std::byte{1});
        auto r1 = values.write(remote);
        REQUIRE(r1.has_value());
        (void)values.place(s1, std::move(*r1));
        REQUIRE((values.find(s1, remote).has_value() && values.activeDomains() == 2));
        values.trimCache();
        REQUIRE(values.find(s1, remote).has_value(), "trimCache keeps copy matching latest stamp");
        const auto s2 = versionOf(values, host, std::byte{2});
        (void)s2;
        values.trimCache();
        REQUIRE(!values.find(s1, remote).has_value(), "trimCache evicts stale cached copy after newer publish");
        REQUIRE(values.poolStats(remote).free == 1);
    }

    // shrinkIdle steps limit down only when enough idle buffers exist and releases completely idle non-latest domains.
    values.setLimits({.buffers = 4});
    auto a1 = values.write(host);
    auto a2 = values.write(host);
    auto a3 = values.write(host);
    REQUIRE((a1 && a2 && a3));
    a1.reset();
    a2.reset();
    a3.reset();
    values.shrinkIdle(2);
    REQUIRE(values.limits().buffers == 3);
    REQUIRE((values.poolStats(remote).allocated == 0 && values.activeDomains() == 1));
    values.shrinkIdle(2);
    REQUIRE(values.limits().buffers == 2);

    values.close();
    REQUIRE(values.idle());
}
}
