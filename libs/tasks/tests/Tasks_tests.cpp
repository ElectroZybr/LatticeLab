#include <lattice-test/Tests.hpp>
// Command queue without any runtime.
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <tasks/Pool.hpp>
#include <tasks/Team.hpp>
#include <tasks/Queue.hpp>
#include <numeric>
#include <set>
#include <vector>

namespace {

TEST(Tasks_runsAtOnceWithoutOwner, Lattice::Fixture) {
    Tasks::Queue queue;
    int value = 0;
    queue.post([&] { value = 1; });
    REQUIRE((value == 1), "no owner: the command runs on the caller");
    REQUIRE((queue.call([&] { return value + 1; }) == 2), "call returns the result");
}

TEST(Tasks_ownerRunsCommandsBetweenSteps, Lattice::Fixture) {
    Tasks::Queue queue;
    std::atomic<bool> stop{false};
    std::thread::id ranOn;
    int steps = 0, seen = -1;
    std::thread owner([&] {
        queue.beginServing();
        while (!stop) {
            queue.runUntil(std::chrono::steady_clock::now() + std::chrono::milliseconds(5),
                           [&] { return stop.load(); });
            ++steps; // owner's own work; commands never overlap it
        }
        queue.endServing();
    });
    while (!queue.serving()) std::this_thread::yield();
    queue.post([&] { ranOn = std::this_thread::get_id(); });
    seen = queue.call([&] { return steps; });
    REQUIRE((ranOn == owner.get_id()), "commands run on the owner thread");
    REQUIRE((seen >= 0), "call waits for the owner");
    stop = true;
    queue.wake();
    owner.join();

    int late = 0;
    queue.post([&] { late = 1; });
    REQUIRE((late == 1), "after serving ends commands run on the caller");
}

TEST(Tasks_submitReturnsResultWithoutWaiting, Lattice::Fixture) {
    Tasks::Queue queue;
    std::atomic<bool> stop{false}, release{false};
    std::thread owner([&] {
        queue.beginServing();
        while (!stop) {
            if (release)
                queue.runUntil(std::chrono::steady_clock::now() + std::chrono::milliseconds(5),
                               [&] { return stop.load(); });
            else
                std::this_thread::yield();
        }
        queue.endServing();
    });
    while (!queue.serving()) std::this_thread::yield();
    auto value = queue.submit([] { return 42; });
    auto failed = queue.submit([]() -> int { throw std::runtime_error("boom"); });
    REQUIRE((value.status() == Async::Completion::Status::Pending), "submit does not wait for the owner");
    std::atomic<bool> notified{false};
    auto subscription = value.subscribe([&] { notified = true; });
    release = true;
    queue.call([] {}); // commands run in order: both results are resolved after it
    REQUIRE((notified && value.get() == 42), "the result carries the value");
    REQUIRE((failed.status() == Async::Completion::Status::Failed), "the exception fails the result, not the owner");
    bool rethrown = false;
    try {
        queue.call([]() -> int { throw std::runtime_error("boom"); });
    } catch (const std::runtime_error&) { rethrown = true; }
    REQUIRE(rethrown, "call rethrows on the caller");
    stop = true;
    queue.wake();
    owner.join();
}
}

void coversEveryRowOnce(Tasks::Pool& pool) {
    REQUIRE((pool.threads() == 4), "threads include the caller");
    for (size_t rows : {size_t(1), size_t(63), size_t(64), size_t(1000), size_t(100'003)})
        for (size_t workers : {1, 2, 3, 4, 8}) {
            std::vector<int> seen(rows, 0);
            std::mutex mutex;
            std::set<std::thread::id> threads;
            pool.forPartitions(rows, workers, [&](size_t begin, size_t end) {
                REQUIRE((begin < end && end <= rows), "a partition is a range of rows");
                REQUIRE((begin % 64 == 0), "partitions start on a grain");
                for (size_t i = begin; i < end; ++i) ++seen[i];
                std::lock_guard lock(mutex);
                threads.insert(std::this_thread::get_id());
            });
            REQUIRE((std::ranges::all_of(seen, [](int v) { return v == 1; })), "every row once");
            REQUIRE((threads.size() <= std::min<size_t>(workers, 4)), "no more threads than workers");
        }
    // Partitions run side by side: each waits until another one has started.
    std::atomic<int> started = 0;
    std::atomic<bool> together = true;
    pool.forPartitions(128, 2, [&](size_t, size_t) {
        ++started;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (started < 2)
            if (std::chrono::steady_clock::now() > until) {
                together = false;
                return;
            }
    });
    REQUIRE((together), "two partitions run at the same time");
    // Many small jobs in a row (the pool is reused), and errors reach the caller.
    std::atomic<size_t> total = 0;
    for (int i = 0; i < 1000; ++i) pool.forPartitions(4096, 4, [&](size_t begin, size_t end) { total += end - begin; });
    REQUIRE((total == 4096 * 1000), "reused for many jobs");
    bool thrown = false;
    try {
        pool.forPartitions(4096, 4, [](size_t begin, size_t) {
            if (begin > 0) throw std::runtime_error("kernel failed");
        });
    } catch (const std::runtime_error&) { thrown = true; }
    REQUIRE((thrown), "a kernel's exception is rethrown");
}

TEST(Tasks_poolCoversEveryRowOnce, Lattice::Fixture) {
    Tasks::Pool pool{4};
    coversEveryRowOnce(pool);
}

// Jobs from two threads at once and a job inside a partition: the stages of a pipeline that
// run side by side, each parallel inside.
TEST(Tasks_poolRunsConcurrentAndNestedJobs, Lattice::Fixture) {
    Tasks::Pool pool{4};
    std::atomic<size_t> total = 0;
    auto job = [&] {
        for (int i = 0; i < 100; ++i)
            pool.forPartitions(4096, 4, [&](size_t begin, size_t end) {
                pool.forPartitions(end - begin, 2, [&](size_t b, size_t e) { total += e - b; });
            });
    };
    std::thread other(job);
    job();
    other.join();
    REQUIRE((total == 2 * 100 * 4096), "every row of every job once");
}

TEST(Tasks_teamSharesAPool, Lattice::Fixture) {
    Tasks::Pool pool{4};
    Tasks::Team team{pool, 0, 1000};
    REQUIRE((team.threadsFor(999) == 1 && team.threadsFor(2500) == 2 && team.threadsFor(1'000'000) == 4));
    team.workers = 3;
    REQUIRE((team.threadsFor(1'000'000) == 3), "a share of the pool chosen by hand");
    Tasks::Pool smt{4, 2};
    REQUIRE((Tasks::Team{smt, 0, 1}.threadsFor(1'000'000) == 2), "by default a thread per core");
    REQUIRE((Tasks::Team{smt, 4, 1}.threadsFor(1'000'000) == 4), "every thread, chosen by hand");
    std::set<std::thread::id> threads;
    team.forRows(999, [&](size_t begin, size_t end) {
        REQUIRE((begin == 0 && end == 999));
        threads.insert(std::this_thread::get_id());
    });
    REQUIRE((threads.size() == 1 && *threads.begin() == std::this_thread::get_id()), "small work stays on the caller");
}
