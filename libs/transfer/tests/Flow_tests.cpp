#include <lattice-test/Tests.hpp>
#include <transfer/Transfer.hpp>
#include <transfer-cpu/Domain.hpp>
#include <transfer-cpu/Storage.hpp>
#include <transfer-cpu/Transport.hpp>
#include <transfer/adapters/Tasks.hpp>
#include <lattice-tools/Exception.hpp>
#include <algorithm>
#include <array>
#include <deque>
#include <limits>
#include <optional>
#include <string>
#include <thread>

namespace {
using namespace Transfer;
constexpr DatasetId Dataset{8, 13};
constexpr DomainId Host{1}, Other{2};
constexpr Layout Layout16{16, 64, 1};
class Inline final : public ExecutorAPI {
public:
    bool accept{true};
    bool post(std::function<void()> task) override {
        if (!accept) return false;
        task();
        return true;
    }
};

// Deterministic delivery control for tests only; production uses Tasks::Queue.
class Queued final : public ExecutorAPI {
public:
    bool post(std::function<void()> task) override {
        tasks.push_back(std::move(task));
        return true;
    }
    void run() {
        while (!tasks.empty()) {
            auto task = std::move(tasks.front());
            tasks.pop_front();
            task();
        }
    }
    std::deque<std::function<void()>> tasks;
};

template<class F>
void rejects(F f) {
    try {
        f();
    } catch (const Lattice::ExceptionBase&) { return; }
    throw std::runtime_error("Expected Transfer rejection");
}
Stamp publish(Source& source, unsigned char value, Changes changes = Changes::full(), Completion produced = {}) {
    auto write = source.write();
    REQUIRE(write.has_value(), "producer has a writable buffer");
    std::ranges::fill(Cpu::map(*write), std::byte{value});
    return write->publish(std::move(changes), std::move(produced)).stamp();
}
class Delayed final : public TransportAPI {
public:
    TransportSupport inspect(const TransferIntent&) const override {
        return {.full = true, .delta = true, .rejection = {}};
    }
    Operation start(TransferJob job) override {
        if (pending.size() == capacity) throw Lattice::Exception<Link>("Controlled transport is busy");
        auto work = std::make_shared<OperationSource>(std::move(job));
        auto operation = work->operation();
        pending.push_back(std::move(work));
        ++starts;
        return operation;
    }
    void finish(bool failure = false) {
        auto work = pending.front();
        pending.pop_front();
        if (failure || work->cancelRequested()) {
            work->fail(std::make_exception_ptr(Lattice::Exception<Link>("Controlled transfer failure")));
        } else {
            auto& job = work->job();
            auto read = job.source().read();
            auto to = Cpu::map(job.destination());
            if (job.base()) {
                auto base = job.base()->read();
                std::ranges::copy(Cpu::map(base), to.begin());
            }
            auto from = Cpu::map(read);
            for (auto range : job.ranges().ranges())
                std::copy_n(from.begin() + range.offset, range.size, to.begin() + range.offset);
            auto count = job.ranges().bytes();
            work->succeed({count, count, job.base() ? to.size() : 0});
        }
        if (auto waiters = std::exchange(freed, nullptr)) waiters->succeed();
        if (closed && pending.empty()) drained.succeed();
    }
    Completion admission() const override {
        if (pending.size() < capacity) return {};
        if (!freed) freed = std::make_shared<CompletionSource>();
        return freed->completion();
    }
    void close() override {
        closed = true;
        if (pending.empty()) drained.succeed();
    }
    Completion drain() const override { return drained.completion(); }
    std::deque<std::shared_ptr<OperationSource>> pending;
    std::size_t starts{}, capacity{std::numeric_limits<std::size_t>::max()};
    bool closed{};
    CompletionSource drained;
    mutable std::shared_ptr<CompletionSource> freed;
};

class Refusing final : public TransportAPI {
public:
    TransportSupport inspect(const TransferIntent&) const override { return {.rejection = "no route to Other"}; }
    Operation start(TransferJob) override { throw Lattice::Exception<Link>("Refusing transport never starts"); }
    void close() override {}
    Completion drain() const override { return {}; }
};

TEST(Transfer_pool_reuse_and_pins, Lattice::Fixture) {
    Cpu::Provider memory{Host};
    BufferPool pool{memory, Layout16, {.buffers = 2, .bytes = 16}};
    REQUIRE(pool.capacity() == 1);
    auto write = pool.acquire();
    const auto* address = &write->storage();
    REQUIRE(!pool.acquire());
    auto available = pool.available();
    int wakes = 0;
    auto token = available.subscribe([&] { ++wakes; });
    REQUIRE(wakes == 0);
    write.reset();
    REQUIRE(wakes == 1);
    auto reused = pool.acquire();
    REQUIRE(&reused->storage() == address);
    REQUIRE(pool.stats().allocations == 1 && pool.stats().reuses == 1);
    pool.close();
    REQUIRE(pool.available().status() == Completion::Status::Failed);
    REQUIRE(!pool.acquire());
    reused.reset();
    REQUIRE(pool.stats().allocated == 0);
    rejects([&] { BufferPool invalid{memory, Layout16, {.buffers = 1, .bytes = 15}}; });
    BufferPool empty{memory, {0}, {.buffers = 1, .bytes = 0}};
    auto zero = empty.acquire();
    REQUIRE(zero && !empty.acquire());
}
TEST(Transfer_single_buffer_alias_and_notification, Lattice::Fixture) {
    Cpu::Provider memory{Host};
    Source source{Dataset, memory, Layout16, {.buffers = 1}};
    Cpu::Transport transport;
    Inline executor;
    Link link{source, memory, transport, executor};
    std::optional<ReadLease> slow;
    int updates = 0;
    auto token = link.followLatest([&](ReadLease read) {
        ++updates;
        slow = std::move(read);
    });
    auto first = publish(source, 1);
    const auto* allocation = &slow->storage();
    REQUIRE(updates == 1);
    REQUIRE(!source.write());
    REQUIRE(!link.read(), "single-buffer visibility is withdrawn before reuse");
    auto available = source.whenWritable();
    int wakes = 0;
    auto ready = available.subscribe([&] { ++wakes; });
    auto cancelled = available.subscribe([&] { wakes += 100; });
    cancelled.reset();
    CompletionSource consumed;
    slow->releaseAfter(consumed.completion());
    slow.reset();
    REQUIRE(wakes == 0 && !source.write());
    consumed.succeed();
    REQUIRE(wakes == 1);
    auto second = publish(source, 2);
    REQUIRE(second.version.revision == first.version.revision + 1);
    REQUIRE(updates == 2 && &slow->storage() == allocation);
    REQUIRE(Cpu::map(*slow).front() == std::byte{2});
    REQUIRE(source.poolStats().allocations == 1);
    REQUIRE(link.poolStats().allocations == 0 && link.stats().copiedBytes == 0);
    link.close();
    link.drain().requireReady();
    REQUIRE(Cpu::map(*slow).front() == std::byte{2}, "close does not revoke external readers");
    source.close();
    slow.reset();
    REQUIRE(source.poolStats().allocated == 0);
}
TEST(Transfer_two_buffer_slow_reader, Lattice::Fixture) {
    Cpu::Provider memory{Host};
    Source source{Dataset, memory, Layout16, {.buffers = 2}};
    Cpu::Transport transport;
    Inline executor;
    Link link{source, memory, transport, executor};
    publish(source, 1);
    auto old = link.read();
    publish(source, 2);
    auto recent = link.read();
    REQUIRE(!source.write());
    REQUIRE(Cpu::map(*old).front() == std::byte{1});
    REQUIRE(Cpu::map(*recent).front() == std::byte{2});
    REQUIRE(link.read()->stamp() == recent->stamp(), "two-buffer backpressure preserves ready visibility");
    old.reset();
    publish(source, 3);
    REQUIRE(Cpu::map(*recent).front() == std::byte{2});
    REQUIRE(source.poolStats().allocations == 2);
    link.close();
    link.drain().requireReady();
}
TEST(Transfer_cpu_full_delta_and_destination_reuse, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset, host, Layout16};
    Cpu::Transport transport;
    Inline executor;
    Link link{source, destination, transport, executor};
    auto a = publish(source, 1);
    int updates = 0;
    auto token = link.followLatest([&](ReadLease read) {
        REQUIRE(read.storage().domain() == Other);
        ++updates;
    });
    REQUIRE(updates == 1, "subscription replays the current ready version");
    auto write = source.write();
    std::ranges::fill(Cpu::map(*write), std::byte{1});
    Cpu::map(*write)[5] = std::byte{7};
    write->publish(Changes::since(a, {{5, 1}}));
    REQUIRE(updates == 2);
    {
        auto read = link.read();
        REQUIRE(Cpu::map(*read)[5] == std::byte{7} && Cpu::map(*read)[4] == std::byte{1});
    }
    REQUIRE(link.stats().copiedBytes == 17 && link.stats().preparedBytes == 16);
    for (int i = 0; i != 20; ++i) publish(source, static_cast<unsigned char>(i));
    REQUIRE(link.poolStats().allocations == 2 && source.poolStats().allocations == 2);
    REQUIRE(!link.error() && !source.observerError());
    token.reset();
    publish(source, 9);
    REQUIRE(updates == 22);
    link.close();
    link.drain().requireReady();
    transport.close();
    transport.drain().requireReady();
}
TEST(Transfer_destination_backpressure_and_single_buffer, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset, host, Layout16};
    Cpu::Transport transport;
    Inline executor;
    Link link{source, destination, transport, executor, {.destination = {.buffers = 1}}};
    publish(source, 1);
    auto old = link.read();
    publish(source, 2);
    REQUIRE(!link.read());
    REQUIRE(Cpu::map(*old).front() == std::byte{1});
    REQUIRE(link.poolStats().allocations == 1);
    old.reset(); // pool event completes pending delivery, no polling
    auto read = link.read();
    REQUIRE(read && Cpu::map(*read).front() == std::byte{2});
    REQUIRE(link.poolStats().allocations == 1);
    link.close();
    link.drain().requireReady();
}
TEST(Transfer_latest_coalescing_and_queued_close, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset}; // independently pinned input: no artificial producer pool limit
    auto send = [&](unsigned char value) {
        auto write = host.allocate(Layout16);
        std::ranges::fill(Cpu::map(write), std::byte{value});
        source.publish(std::move(write));
    };
    Cpu::Transport transport;
    Queued executor;
    Link link{source, destination, transport, executor};
    int updates = 0;
    unsigned char last = 0;
    auto token = link.followLatest([&](ReadLease read) {
        ++updates;
        last = static_cast<unsigned char>(Cpu::map(read).front());
    });
    send(1);
    send(2);
    send(3);
    executor.run();
    REQUIRE(updates == 1 && last == 3);
    REQUIRE(link.stats().copiedBytes == 16);
    send(4);
    link.close();
    REQUIRE(link.drain().status() == Completion::Status::Pending);
    executor.run();
    link.drain().requireReady();
    REQUIRE(updates == 1);
}
TEST(Transfer_pending_producer_and_failed_transfer, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset, host, Layout16};
    Delayed transport;
    Inline executor;
    Link link{source, destination, transport, executor};
    int updates = 0;
    auto token = link.followLatest([&](ReadLease) { ++updates; });
    CompletionSource producer;
    auto a = publish(source, 1, Changes::full(), producer.completion());
    REQUIRE(transport.starts == 0);
    producer.succeed();
    REQUIRE(transport.starts == 1 && !link.read());
    transport.finish();
    REQUIRE(updates == 1 && link.read()->stamp() == a);
    publish(source, 2);
    transport.finish(true);
    REQUIRE(updates == 1 && link.read()->stamp() == a && link.error());
    publish(source, 3);
    REQUIRE(transport.pending.size() == 1);
    auto drain = link.drain();
    link.close();
    REQUIRE(drain.status() == Completion::Status::Pending);
    REQUIRE(transport.pending.front()->cancelRequested());
    transport.finish();
    drain.requireReady();
    REQUIRE(updates == 1);
}
TEST(Transfer_destroy_link_while_native_work_is_pending, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset, host, Layout16};
    Delayed transport;
    Inline executor;
    auto link = std::make_unique<Link>(source, destination, transport, executor);
    publish(source, 1);
    auto drain = link->drain();
    link.reset();
    source.close();
    REQUIRE(drain.status() == Completion::Status::Pending);
    REQUIRE(source.poolStats().allocated == 1, "source memory stays pinned by native work");
    transport.finish();
    drain.requireReady();
    REQUIRE(source.poolStats().allocated == 0);
}
TEST(Transfer_latest_does_not_cancel_started_work, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset};
    auto send = [&](unsigned char value) {
        auto write = host.allocate(Layout16);
        std::ranges::fill(Cpu::map(write), std::byte{value});
        return source.publish(std::move(write)).stamp();
    };
    Delayed transport;
    Inline executor;
    Link link{source, destination, transport, executor};
    std::vector<Stamp> delivered;
    auto token = link.followLatest([&](ReadLease read) { delivered.push_back(read.stamp()); });
    auto first = send(1);
    send(2);
    auto third = send(3);
    REQUIRE(transport.starts == 1 && !transport.pending.front()->cancelRequested());
    transport.finish();
    REQUIRE(delivered.size() == 1 && delivered.front() == first);
    REQUIRE(transport.starts == 2 && transport.pending.front()->job().source().stamp() == third);
    transport.finish();
    REQUIRE(delivered.size() == 2 && delivered.back() == third);
    REQUIRE(link.stats().copiedBytes == 32);
    link.close();
    link.drain().requireReady();
}
TEST(Transfer_close_cancels_pending_notifications, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset, host, Layout16};
    Cpu::Transport transport;
    Inline executor;
    Link link{source, destination, transport, executor, {.destination = {.buffers = 1}}};
    int updates = 0;
    auto token = link.followLatest([&](ReadLease) { ++updates; });
    publish(source, 1);
    auto reader = link.read();
    publish(source, 2); // waits for reader to return the only destination buffer
    link.close();
    link.drain().requireReady();
    reader.reset();
    REQUIRE(updates == 1 && link.poolStats().allocated == 0);
    Source pendingSource{{8, 14}, host, Layout16};
    Link waiting{pendingSource, destination, transport, executor};
    CompletionSource producer;
    publish(pendingSource, 3, Changes::full(), producer.completion());
    auto sub = waiting.followLatest([&](ReadLease) { ++updates; });
    waiting.close();
    waiting.drain().requireReady();
    producer.succeed();
    REQUIRE(updates == 1, "closed Link never delivers a late producer result");
}
TEST(Transfer_tasks_queue_and_producer_thread, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset, host, Layout16};
    Cpu::Transport transport;
    ::Tasks::Queue queue;
    queue.beginServing();
    Transfer::Tasks::Executor executor{queue};
    Link link{source, destination, transport, executor};
    const auto owner = std::this_thread::get_id();
    bool delivered = false, correctThread = false;
    auto token = link.followLatest([&](ReadLease) {
        delivered = true;
        correctThread = std::this_thread::get_id() == owner;
    });
    std::exception_ptr failure;
    std::thread producer([&] {
        try {
            auto write = source.write();
            std::ranges::fill(Cpu::map(*write), std::byte{5});
            write->publish();
        } catch (...) { failure = std::current_exception(); }
    });
    producer.join();
    if (failure) std::rethrow_exception(failure);
    queue.runUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1), [&] { return delivered; });
    REQUIRE(delivered && correctThread);
    link.close();
    link.drain().requireReady();
    executor.close();
    REQUIRE(!executor.post([] {}));
    queue.endServing();
}
TEST(Transfer_closed_source_and_orphan_write, Lattice::Fixture) {
    Cpu::Provider host{Host};
    std::optional<Source::Write> orphan;
    {
        Source source{Dataset, host, Layout16, {.buffers = 1}};
        orphan = source.write();
        source.close();
        REQUIRE(!source.write());
        REQUIRE(source.whenWritable().status() == Completion::Status::Failed);
        rejects([&] { orphan->publish(); });
    }
    rejects([&] { orphan->publish(); });
    orphan.reset();
    Source source{Dataset, host, Layout16};
    rejects([&] { source.publish(host.allocate(Layout16)); });
}
TEST(Transfer_callback_reentrancy_and_executor_rejection, Lattice::Fixture) {
    Cpu::Provider host{Host};
    Source source{Dataset, host, Layout16};
    Cpu::Transport transport;
    Inline executor;
    Link link{source, host, transport, executor};
    int updates = 0;
    auto token = link.followLatest([&](ReadLease) {
        ++updates;
        link.close();
    });
    publish(source, 1);
    link.drain().requireReady();
    REQUIRE(updates == 1);
    Inline refused;
    refused.accept = false;
    Link rejected{source, host, transport, refused};
    REQUIRE(rejected.error());
    REQUIRE(rejected.drain().status() == Completion::Status::Pending);
    refused.accept = true;
    rejected.close();
    rejected.drain().requireReady();
}

TEST(Transfer_busy_shared_transport_keeps_versions, Lattice::Fixture) {
    Cpu::Provider host{Host}, receiver{Other};
    Delayed transport;
    transport.capacity = 1;
    Inline executor;
    Source first{{8, 21}, host, Layout16, {.buffers = 2}};
    Source second{{8, 22}, host, Layout16, {.buffers = 2}};
    Source third{{8, 23}, host, Layout16, {.buffers = 2}};
    Link a{first, receiver, transport, executor};
    Link b{second, receiver, transport, executor};
    Link c{third, receiver, transport, executor};
    publish(first, 1);
    const auto secondStamp = publish(second, 2);
    const auto thirdStamp = publish(third, 3);
    REQUIRE(transport.starts == 1 && transport.admission().status() == Completion::Status::Pending);
    const auto latest = publish(first, 4); // a newer version while the transport is busy
    while (!transport.pending.empty()) transport.finish();
    REQUIRE(a.read()->stamp() == latest && b.read()->stamp() == secondStamp && c.read()->stamp() == thirdStamp);
    REQUIRE(!a.error() && !b.error() && !c.error(), "busy refusals are transient");
    REQUIRE(std::ranges::all_of(Cpu::map(*c.read()), [](std::byte v) { return v == std::byte{3}; }));
    for (auto* link : {&a, &b, &c}) {
        link->close();
        link->drain().requireReady();
    }
}

TEST(Transfer_link_reports_transport_rejection, Lattice::Fixture) {
    Cpu::Provider host{Host}, receiver{Other};
    Refusing transport;
    Inline executor;
    Source source{Dataset, host, Layout16, {.buffers = 1}};
    Link link{source, receiver, transport, executor};
    publish(source, 5);
    REQUIRE(link.error() != nullptr && !link.read());
    try {
        std::rethrow_exception(link.error());
    } catch (const std::exception& e) {
        REQUIRE(std::string_view{e.what()}.find("no route to Other") != std::string_view::npos,
                "the transport's reason reaches the Link error");
    }
    link.close();
    link.drain().requireReady();
}

TEST(Transfer_link_follows_a_new_layout, Lattice::Fixture) {
    Cpu::Provider host{Host}, receiver{Other};
    Cpu::Transport transport;
    Inline executor;
    Source source{Dataset};
    Link link{source, receiver, transport, executor};
    std::vector<std::uint64_t> sizes;
    auto token = link.followLatest([&](ReadLease read) { sizes.push_back(read.storage().layout().bytes); });
    const auto publishBytes = [&](std::uint64_t bytes, unsigned char value) {
        auto write = Cpu::allocate(Host, {bytes, 64, 1});
        std::ranges::fill(Cpu::map(write), std::byte{value});
        return source.publish(std::move(write));
    };
    publishBytes(16, 1);
    std::optional<ReadLease> held = link.read();
    publishBytes(48, 2);
    REQUIRE(!link.error(), "a new layout is not an error");
    REQUIRE((sizes == std::vector<std::uint64_t>{16, 48}), "both layouts are delivered");
    REQUIRE(link.read()->stamp().version.epoch != held->stamp().version.epoch, "a new epoch");
    REQUIRE(Cpu::map(*held)[0] == std::byte{1} && Cpu::map(*link.read())[47] == std::byte{2},
            "a reader of the old layout keeps its bytes");
    held.reset();
    link.close();
    link.drain().requireReady();
}

TEST(Transfer_input_holds_latest_until_readers_release, Lattice::Fixture) {
    Inline executor;
    Cpu::Domain consumer{Other, executor};
    Cpu::Provider host{Host};
    Source source{Dataset, host, Layout16};
    Input input{source, consumer};
    REQUIRE(!input.latest() && !input.read(), "nothing before the first version");
    publish(source, 3);
    auto first = input.latest();
    REQUIRE(first && first->storage().domain() == Other && Cpu::map(*first)[0] == std::byte{3});
    publish(source, 4);
    REQUIRE(Cpu::map(*input.latest())[0] == std::byte{4} && Cpu::map(*first)[0] == std::byte{3});
    auto movable = input.read();
    REQUIRE(movable && Cpu::map(*movable)[0] == std::byte{4});
    auto snapshot = std::optional{movable->snapshot()};
    REQUIRE(snapshot->stamp() == movable->stamp());
    input.close();
    REQUIRE(!input.latest() && !input.read() && !input.idle(), "a reader still holds a version");
    first.reset();
    CompletionSource consumed;
    movable->releaseAfter(consumed.completion());
    movable.reset();
    REQUIRE(!input.idle(), "releaseAfter retains the shared Input reader until physical consumption");
    consumed.succeed();
    REQUIRE(!input.idle(), "a Snapshot derived from an Input read retains the same shared owner");
    snapshot.reset();
    REQUIRE(input.idle());
    consumer.transport().close();
    consumer.transport().drain().requireReady();
}
Snapshot send(Source& source, Cpu::Provider& host, unsigned char value, Completion produced = {}) {
    auto write = host.allocate(Layout16);
    std::ranges::fill(Cpu::map(write), std::byte{value});
    return source.publish(std::move(write), Changes::full(), std::move(produced));
}
std::byte first(const Request& request) { return Cpu::map(request.read()).front(); }

TEST(Transfer_exact_request_keeps_its_version_behind_latest, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset};
    Delayed transport;
    Inline executor;
    Link link{source, destination, transport, executor};
    auto a = send(source, host, 1);
    transport.finish();
    send(source, host, 2);
    transport.finish();
    auto request = link.request(a);
    REQUIRE(request.status() == Request::Status::Pending && transport.pending.size() == 1);
    REQUIRE(transport.pending.front()->job().mode() == TransferMode::Full, "a newer base cannot be a delta base");
    transport.finish();
    REQUIRE(request.status() == Request::Status::Ready && request.target() == a.stamp());
    REQUIRE(request.completion().status() == Completion::Status::Ready);
    REQUIRE(first(request) == std::byte{1} && request.read().storage().domain() == Other);
    REQUIRE(Cpu::map(*link.read()).front() == std::byte{2}, "an older exact result does not replace latest");
    REQUIRE(!link.error());
    link.close();
    link.drain().requireReady();
    REQUIRE(first(request) == std::byte{1}, "the request holds its result after close");
}
TEST(Transfer_exact_and_latest_alternate_and_share_work, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset};
    Delayed transport;
    Inline executor;
    Link link{source, destination, transport, executor};
    auto v1 = send(source, host, 1);
    auto r1 = std::optional{link.request(v1)}; // the same version latest is already moving
    auto v2 = send(source, host, 2);
    auto r2 = link.request(v2);
    auto v3 = send(source, host, 3);
    auto r3 = link.request(v3);
    REQUIRE(transport.starts == 1);
    transport.finish();
    REQUIRE(r1->status() == Request::Status::Ready && first(*r1) == std::byte{1}, "served by the latest result");
    REQUIRE(transport.pending.front()->job().source().stamp() == v2.stamp(), "exact goes first");
    transport.finish();
    REQUIRE(first(r2) == std::byte{2});
    REQUIRE(transport.pending.empty(), "r1 and the visible r2 hold both destination buffers");
    r1.reset();
    REQUIRE(transport.pending.size() == 1, "a released result frees the destination buffer");
    REQUIRE(transport.pending.front()->job().source().stamp() == v3.stamp(), "then latest gets its turn");
    transport.finish();
    REQUIRE(r3.status() == Request::Status::Ready && first(r3) == std::byte{3});
    REQUIRE(transport.starts == 3 && transport.pending.empty(), "r3 is the new latest: no second copy");
    REQUIRE(link.read()->stamp() == v3.stamp());
    link.close();
    link.drain().requireReady();
}
TEST(Transfer_exact_requests_share_results_and_delta_bases, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset};
    std::array<std::byte, 16> bytes{};
    std::optional<Stamp> previous;
    auto change = [&](std::size_t at, unsigned char value) {
        bytes[at] = std::byte{value};
        auto write = host.allocate(Layout16);
        std::ranges::copy(bytes, Cpu::map(write).begin());
        auto changes = previous ? Changes::since(*previous, {{at, 1}}) : Changes::full();
        auto snapshot = source.publish(std::move(write), std::move(changes));
        previous = snapshot.stamp();
        return snapshot;
    };
    Delayed transport;
    Inline executor;
    Link link{source, destination, transport, executor, {.destination = {.buffers = 4}}};
    change(0, 1);
    transport.finish();
    auto v2 = change(0, 2);
    auto v3 = change(1, 3);
    change(2, 4);
    transport.finish(); // latest v2 was already moving
    auto early = std::optional{link.request(v2)};
    REQUIRE(early->status() == Request::Status::Ready, "the visible version does not wait for latest v4");
    early.reset();
    transport.finish(); // latest v4
    auto a = link.request(v2);
    auto b = link.request(v2);
    REQUIRE(transport.starts == 4 && transport.pending.size() == 1, "one transfer for both requests");
    transport.finish();
    REQUIRE(&a.read().storage() == &b.read().storage() && first(a) == std::byte{2});
    auto c = link.request(v2);
    REQUIRE(c.status() == Request::Status::Ready && &c.read().storage() == &a.read().storage(),
            "a held result is reused without a transfer");
    auto d = link.request(v3);
    auto& job = transport.pending.front()->job();
    REQUIRE(job.mode() == TransferMode::Delta && job.base()->stamp() == v2.stamp(),
            "the previous exact result, not the newer latest, is the delta base");
    REQUIRE(job.ranges().bytes() == 1);
    transport.finish();
    REQUIRE(Cpu::map(d.read())[0] == std::byte{2} && Cpu::map(d.read())[1] == std::byte{3} &&
            Cpu::map(d.read())[2] == std::byte{0});
    link.close();
    link.drain().requireReady();
}
TEST(Transfer_link_chain_delta_on_second_hop, Lattice::Fixture) {
    Cpu::Provider host{Host}, middle{Other}, far{DomainId{3}};
    Source source{Dataset, host, Layout16};
    Cpu::Transport transport;
    Inline executor;
    Link first{source, middle, transport, executor};
    Link second{first.replica(), far, transport, executor};
    auto a = publish(source, 1);
    auto write = source.write();
    std::ranges::fill(Cpu::map(*write), std::byte{1});
    Cpu::map(*write)[5] = std::byte{7};
    auto b = write->publish(Changes::since(a, {{5, 1}})).stamp();
    auto read = second.read();
    REQUIRE(read && read->stamp() == b && read->storage().domain() == DomainId{3});
    REQUIRE(Cpu::map(*read)[5] == std::byte{7} && Cpu::map(*read)[4] == std::byte{1});
    REQUIRE(second.stats().copiedBytes == 17, "the middle replica journal gives the second hop its delta");
    first.close();
    REQUIRE(second.drain().status() == Completion::Status::Ready, "closing a created replica closes its followers");
    first.drain().requireReady();
}
TEST(Transfer_route_carries_a_version_through_its_hops, Lattice::Fixture) {
    Cpu::Provider host{Host}, middle{Other}, far{DomainId{3}};
    Source source{Dataset, host, Layout16};
    Cpu::Transport transport;
    Inline executor;
    Route route{source, {{middle, transport}, {far, transport}}, executor};
    int seen = 0;
    auto following = route.followLatest([&](ReadLease) { ++seen; });
    const auto stamp = publish(source, 5);
    auto read = route.read();
    REQUIRE(read && read->stamp() == stamp && read->storage().domain() == DomainId{3}, "the end of the chain");
    CHECK(Cpu::map(*read)[9] == std::byte{5} && seen == 1, "with its bytes, once");
    CHECK(route.hops() == 2 && route.hop(0).stats().copiedBytes == 16 && route.hop(1).stats().copiedBytes == 16,
          "each hop carried the whole version");
    CHECK(!route.error(), "no failure");
    read.reset();
    route.close();
    REQUIRE(route.drain().status() == Completion::Status::Ready, "every hop is over");
}

TEST(Transfer_route_drains_only_after_all_hops, Lattice::Fixture) {
    Cpu::Provider host{Host}, middle{Other}, far{DomainId{3}};
    Source source{Dataset, host, Layout16};
    Cpu::Transport transport;
    Queued executor;
    Route route{source, {{middle, transport}, {far, transport}}, executor};
    route.close();
    CHECK(route.drain().status() == Completion::Status::Pending, "the executor has not run yet");
    executor.run();
    CHECK(route.drain().status() == Completion::Status::Ready, "every hop is over");
}

TEST(Transfer_route_shows_the_failure_of_a_hop, Lattice::Fixture) {
    Cpu::Provider host{Host}, middle{Other}, far{DomainId{3}};
    Source source{Dataset, host, Layout16};
    Cpu::Transport transport;
    Refusing refusing;
    Inline executor;
    Route route{source, {{middle, transport}, {far, refusing}}, executor};
    publish(source, 1);
    CHECK(route.hop(0).read().has_value(), "the first hop delivered");
    CHECK(!route.read().has_value() && route.error(), "the second did not, and the Route says so");
    route.close();
    REQUIRE(route.drain().status() == Completion::Status::Ready);
    bool empty = false;
    try {
        Route none{source, {}, executor};
    } catch (const Lattice::ExceptionBase&) { empty = true; }
    CHECK(empty, "a Route of no hops");
}

TEST(Transfer_projection_moves_only_its_parts, Lattice::Fixture) {
    // Three "columns" of 16 bytes; the reader takes the first and the last.
    constexpr Layout Columns{48, 16, 3};
    Cpu::Provider host{Host}, near{Other}, far{DomainId{3}};
    Source source{Dataset};
    std::array<std::byte, 48> bytes{};
    std::optional<Stamp> previous;
    auto change = [&](std::size_t at, std::size_t size, unsigned char value) {
        std::fill_n(bytes.begin() + at, size, std::byte{value});
        auto write = host.allocate(Columns);
        std::ranges::copy(bytes, Cpu::map(write).begin());
        auto changes = previous ? Changes::since(*previous, {{at, size}}) : Changes::full();
        auto snapshot = source.publish(std::move(write), std::move(changes));
        previous = snapshot.stamp();
        return snapshot;
    };
    Cpu::Transport transport;
    Inline executor;
    Link link{source, near, transport, executor, {.projection = Projection{{{0, 16}, {32, 16}}}}};
    auto v1 = change(0, 48, 1);
    change(32, 16, 3);
    {
        auto read = link.read();
        REQUIRE(read && read->storage().layout().bytes == 32 && read->stamp() == previous);
        REQUIRE(Cpu::map(*read)[0] == std::byte{1} && Cpu::map(*read)[16] == std::byte{3});
    }
    const auto copied = link.stats().copiedBytes;
    REQUIRE(copied == 32 + 16, "the full projection, then the changed part only");
    change(16, 16, 2); // outside the projection: a new version, nothing to copy
    REQUIRE(link.read()->stamp() == previous && link.stats().copiedBytes == copied);
    change(40, 1, 9);
    REQUIRE(Cpu::map(*link.read())[24] == std::byte{9} && link.stats().copiedBytes == copied + 1);
    // The projected Replica is a source in its own coordinates: the next hop moves 1 byte too.
    Link next{link.replica(), far, transport, executor};
    change(41, 1, 8);
    REQUIRE(Cpu::map(*next.read())[25] == std::byte{8} && next.stats().copiedBytes == 32 + 1);
    // An exact older version arrives projected too.
    auto old = link.request(v1);
    REQUIRE(old.read().storage().layout().bytes == 32 && Cpu::map(old.read())[16] == std::byte{1});
    rejects([] { Projection{{{16, 16}, {0, 16}}}; });
    rejects([] { Projection{{{0, 0}}}; });
    next.close();
    link.close();
    link.drain().requireReady();
}
TEST(Transfer_exact_request_backpressure_cancel_and_close, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset};
    Delayed transport;
    Inline executor;
    Link link{source, destination, transport, executor, {.requests = 1}};
    send(source, host, 1); // latest in flight
    auto v2 = send(source, host, 2);
    auto queued = link.request(v2);
    auto refused = link.request(v2);
    REQUIRE(refused.status() == Request::Status::Failed);
    rejects([&] { refused.read(); });
    int completions = 0;
    auto token = queued.completion().subscribe([&] { ++completions; });
    queued.cancel();
    REQUIRE(queued.status() == Request::Status::Cancelled && completions == 1);
    REQUIRE(queued.completion().status() == Completion::Status::Failed);
    rejects([&] { queued.read(); });
    queued.cancel();
    REQUIRE(completions == 1, "a second cancel changes nothing");
    auto retry = link.request(v2);
    REQUIRE(retry.status() == Request::Status::Pending, "cancel frees the queue slot");
    rejects([&] { retry.read(); });
    auto other = Source{DatasetId{9, 9}};
    rejects([&] { link.request(send(other, host, 7)); });
    link.close();
    REQUIRE(retry.status() == Request::Status::Failed, "close fails queued requests");
    rejects([&] { link.request(v2); });
    transport.finish();
    link.drain().requireReady();
    REQUIRE(transport.starts == 1);
}
TEST(Transfer_exact_request_waits_for_its_producer, Lattice::Fixture) {
    Cpu::Provider host{Host}, destination{Other};
    Source source{Dataset};
    Delayed transport;
    Inline executor;
    Link link{source, destination, transport, executor};
    CompletionSource slow, broken, latest;
    auto pending = send(source, host, 1, slow.completion());
    auto request = link.request(pending);
    auto failed = link.request(send(source, host, 2, broken.completion()));
    auto v3 = send(source, host, 3, latest.completion());
    REQUIRE(transport.starts == 0);
    broken.fail(std::make_exception_ptr(Lattice::Exception<Link>("producer failed")));
    REQUIRE(failed.status() == Request::Status::Failed && transport.starts == 0);
    latest.succeed();
    slow.succeed();
    REQUIRE(transport.starts == 1 && transport.pending.front()->job().source().stamp() == v3.stamp());
    transport.finish();
    REQUIRE(transport.pending.front()->job().source().stamp() == pending.stamp());
    transport.finish(true);
    REQUIRE(request.status() == Request::Status::Failed, "a failed transfer fails the request");
    REQUIRE(!link.error(), "exact failures belong to the request, not to latest");
    REQUIRE(link.read()->stamp() == v3.stamp());
    link.close();
    link.drain().requireReady();
}
TEST(Transfer_exact_request_alias_in_the_same_domain, Lattice::Fixture) {
    Cpu::Provider memory{Host};
    Source source{Dataset, memory, Layout16};
    Cpu::Transport transport;
    Inline executor;
    Link link{source, memory, transport, executor};
    auto a = source.write();
    std::ranges::fill(Cpu::map(*a), std::byte{5});
    auto snapshot = a->publish();
    auto request = link.request(snapshot);
    REQUIRE(request.status() == Request::Status::Ready && first(request) == std::byte{5});
    REQUIRE(&request.read().storage() == &snapshot.storage() && link.stats().copiedBytes == 0);
    link.close();
    link.drain().requireReady();
}
}
