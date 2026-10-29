#include <lattice-test/Tests.hpp>
#include <transfer/Transfer.hpp>
#include <transfercpu/Domain.hpp>
#include <transfercpu/Storage.hpp>
#include <transfercpu/Transport.hpp>
#include <transfertasks/Executor.hpp>
#include <Lattice/tools/Exception.hpp>
#include <algorithm>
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
    auto write = source.tryWrite();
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
    auto write = pool.tryAcquire();
    const auto* address = &write->storage();
    REQUIRE(!pool.tryAcquire());
    auto available = pool.available();
    int wakes = 0;
    auto token = available.subscribe([&] { ++wakes; });
    REQUIRE(wakes == 0);
    write.reset();
    REQUIRE(wakes == 1);
    auto reused = pool.tryAcquire();
    REQUIRE(&reused->storage() == address);
    REQUIRE(pool.stats().allocations == 1 && pool.stats().reuses == 1);
    pool.close();
    REQUIRE(pool.available().status() == Completion::Status::Failed);
    REQUIRE(!pool.tryAcquire());
    reused.reset();
    REQUIRE(pool.stats().allocated == 0);
    rejects([&] { BufferPool invalid{memory, Layout16, {.buffers = 1, .bytes = 15}}; });
    BufferPool empty{memory, {0}, {.buffers = 1, .bytes = 0}};
    auto zero = empty.tryAcquire();
    REQUIRE(zero && !empty.tryAcquire());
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
    REQUIRE(!source.tryWrite());
    REQUIRE(!link.tryRead(), "single-buffer visibility is withdrawn before reuse");
    auto available = source.whenWritable();
    int wakes = 0;
    auto ready = available.subscribe([&] { ++wakes; });
    auto cancelled = available.subscribe([&] { wakes += 100; });
    cancelled.reset();
    CompletionSource consumed;
    slow->releaseAfter(consumed.completion());
    slow.reset();
    REQUIRE(wakes == 0 && !source.tryWrite());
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
    auto old = link.tryRead();
    publish(source, 2);
    auto recent = link.tryRead();
    REQUIRE(!source.tryWrite());
    REQUIRE(Cpu::map(*old).front() == std::byte{1});
    REQUIRE(Cpu::map(*recent).front() == std::byte{2});
    REQUIRE(link.tryRead()->stamp() == recent->stamp(), "two-buffer backpressure preserves ready visibility");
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
    auto write = source.tryWrite();
    std::ranges::fill(Cpu::map(*write), std::byte{1});
    Cpu::map(*write)[5] = std::byte{7};
    write->publish(Changes::since(a, {{5, 1}}));
    REQUIRE(updates == 2);
    {
        auto read = link.tryRead();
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
    auto old = link.tryRead();
    publish(source, 2);
    REQUIRE(!link.tryRead());
    REQUIRE(Cpu::map(*old).front() == std::byte{1});
    REQUIRE(link.poolStats().allocations == 1);
    old.reset(); // pool event completes pending delivery, no polling
    auto read = link.tryRead();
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
    REQUIRE(transport.starts == 1 && !link.tryRead());
    transport.finish();
    REQUIRE(updates == 1 && link.tryRead()->stamp() == a);
    publish(source, 2);
    transport.finish(true);
    REQUIRE(updates == 1 && link.tryRead()->stamp() == a && link.error());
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
    auto reader = link.tryRead();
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
            auto write = source.tryWrite();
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
        orphan = source.tryWrite();
        source.close();
        REQUIRE(!source.tryWrite());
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
    REQUIRE(a.tryRead()->stamp() == latest && b.tryRead()->stamp() == secondStamp &&
            c.tryRead()->stamp() == thirdStamp);
    REQUIRE(!a.error() && !b.error() && !c.error(), "busy refusals are transient");
    REQUIRE(std::ranges::all_of(Cpu::map(*c.tryRead()), [](std::byte v) { return v == std::byte{3}; }));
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
    REQUIRE(link.error() != nullptr && !link.tryRead());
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
    std::optional<ReadLease> held = link.tryRead();
    publishBytes(48, 2);
    REQUIRE(!link.error(), "a new layout is not an error");
    REQUIRE((sizes == std::vector<std::uint64_t>{16, 48}), "both layouts are delivered");
    REQUIRE(link.tryRead()->stamp().version.epoch != held->stamp().version.epoch, "a new epoch");
    REQUIRE(Cpu::map(*held)[0] == std::byte{1} && Cpu::map(*link.tryRead())[47] == std::byte{2},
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
    REQUIRE(!input.latest() && !input.tryRead(), "nothing before the first version");
    publish(source, 3);
    auto first = input.latest();
    REQUIRE(first && first->storage().domain() == Other && Cpu::map(*first)[0] == std::byte{3});
    publish(source, 4);
    REQUIRE(Cpu::map(*input.latest())[0] == std::byte{4} && Cpu::map(*first)[0] == std::byte{3});
    auto movable = input.tryRead();
    REQUIRE(movable && Cpu::map(*movable)[0] == std::byte{4});
    auto snapshot = std::optional{movable->snapshot()};
    REQUIRE(snapshot->stamp() == movable->stamp());
    input.close();
    REQUIRE(!input.latest() && !input.tryRead() && !input.idle(), "a reader still holds a version");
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
}
