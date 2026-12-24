#include <lattice-test/Tests.hpp>
// Command queue without any runtime.
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <tasks/Pool.hpp>
#include <tasks/Team.hpp>
#include <tasks/Loop.hpp>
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

namespace {
struct Counted {
    std::atomic<int> runs = 0;
    std::atomic<std::thread::id> thread;
    void operator()() {
        ++runs;
        thread = std::this_thread::get_id();
    }
};
} // namespace

// A failed step ends the loop, not its queue: later commands run on their callers instead of waiting for a
// thread that is gone (a dead simulation used to hang every read of its exports and the shutdown).
TEST(Tasks_failedLoopReleasesItsQueue, Lattice::Fixture) {
    Tasks::Queue commands;
    Tasks::Loop loop{[] { throw std::runtime_error("step failed"); }, commands, std::chrono::hours(1)};
    bool failed = false;
    std::thread worker([&] {
        try {
            loop.run();
        } catch (const std::runtime_error&) { failed = true; }
    });
    worker.join();
    REQUIRE((failed && !commands.serving()), "the failure leaves the loop and stops serving");
    REQUIRE((commands.call([] { return 7; }) == 7), "a command after the failure runs at once");
}

// The loop's commands run on its thread, between its steps; an extra step is one more step.
TEST(Tasks_loopRunsCommandsBetweenItsSteps, Lattice::Fixture) {
    Counted step;
    Tasks::Queue commands;
    Tasks::Loop loop{std::ref(step), commands, std::chrono::hours(1)};
    std::thread worker([&] { loop.run(); });
    // The first step comes right away, the next one in an hour.
    while (loop.steps() == 0) std::this_thread::yield();
    REQUIRE((commands.call([] { return std::this_thread::get_id(); }) == worker.get_id()),
            "commands run on the loop's thread");
    const auto before = commands.call([&] { return loop.steps(); });
    commands.call([&] { loop.step(); });
    REQUIRE((commands.call([&] { return loop.steps(); }) == before + 1), "an extra step between the loop's steps");
    const auto stopped = std::chrono::steady_clock::now();
    loop.requestStop();
    worker.join();
    REQUIRE((std::chrono::steady_clock::now() - stopped < std::chrono::seconds(1)), "stop wakes the loop");
    REQUIRE((step.runs == 2), "one step per period, and the extra one");
}

// A run of steps is a job: back to back, not once a period, with its own progress.
TEST(Tasks_loopRunsStepsAsAJob, Lattice::Fixture) {
    Counted step;
    Tasks::Queue commands;
    Tasks::Loop loop{std::ref(step), commands, std::chrono::hours(1)};
    const auto at = loop.runSteps(3);
    REQUIRE((step.runs == 3 && at.progress().done == 3 && at.completion().status() == Async::Completion::Status::Ready),
            "without a loop the steps run at once");
    std::thread worker([&] { loop.run(); });
    while (loop.steps() == 3) std::this_thread::yield();
    const auto job = commands.call([&] { return loop.runSteps(50); });
    const auto started = std::chrono::steady_clock::now();
    while (job.completion().status() == Async::Completion::Status::Pending) std::this_thread::yield();
    REQUIRE((std::chrono::steady_clock::now() - started < std::chrono::seconds(5)), "steps do not wait for the period");
    REQUIRE((job.progress().done == 50 && job.progress().total == 50 &&
             job.completion().status() == Async::Completion::Status::Ready));
    loop.requestStop();
    worker.join();
}

// A cancelled or replaced run ends as a failure; the loop goes on.
TEST(Tasks_loopRunIsCancelledOrReplaced, Lattice::Fixture) {
    Counted step;
    Tasks::Queue commands;
    Tasks::Loop loop{std::ref(step), commands, std::chrono::hours(1)};
    std::thread worker([&] { loop.run(); });
    while (loop.steps() == 0) std::this_thread::yield(); // serving: commands go to the loop's thread
    const auto endless = commands.call([&] { return loop.runSteps(uint64_t(1) << 60); });
    while (endless.progress().done < 10) std::this_thread::yield();
    endless.requestCancel();
    while (endless.completion().status() == Async::Completion::Status::Pending) std::this_thread::yield();
    REQUIRE((endless.completion().status() == Async::Completion::Status::Failed &&
             endless.progress().phase == "cancelled"));
    const auto first = commands.call([&] { return loop.runSteps(uint64_t(1) << 60); });
    const auto second = commands.call([&] { return loop.runSteps(5); });
    REQUIRE((first.completion().status() == Async::Completion::Status::Failed), "a new run replaces the old one");
    while (second.completion().status() == Async::Completion::Status::Pending) std::this_thread::yield();
    REQUIRE((second.progress().done == 5));
    const auto stopped = commands.call([&] { return loop.runSteps(uint64_t(1) << 60); });
    loop.requestStop();
    worker.join();
    REQUIRE((stopped.completion().status() == Async::Completion::Status::Failed), "stopping the loop ends its run");
}

// Pause holds automatic steps while keeping commands and runSteps working; live period changes wake immediately.
TEST(Tasks_loopPauseAndRateControl, Lattice::Fixture) {
    Counted step;
    Tasks::Queue commands;
    Tasks::Loop loop{std::ref(step), commands, std::chrono::hours(1)};
    loop.setPaused(true);
    std::thread worker([&] { loop.run(); });
    struct Guard {
        Tasks::Loop& loop;
        std::thread& worker;
        ~Guard() {
            loop.requestStop();
            if (worker.joinable()) worker.join();
        }
    } guard{loop, worker};
    while (!commands.serving()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    REQUIRE((loop.steps() == 0), "starting paused does not execute an automatic step");

    const auto job = commands.call([&] { return loop.runSteps(3); });
    while (job.completion().status() == Async::Completion::Status::Pending) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    REQUIRE((loop.steps() == 3 && step.runs == 3), "runSteps works while paused and stays paused afterward");

    // Unpausing right after runSteps respects the 1h period; shortening to 1ms wakes the loop without waiting an hour.
    loop.setPaused(false);
    commands.call([] {});
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    REQUIRE((loop.steps() == 3), "unpausing respects the remaining period after recent steps");

    const auto waitForSteps = [&](uint64_t target) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (loop.steps() < target && std::chrono::steady_clock::now() < until) std::this_thread::yield();
        return loop.steps() >= target;
    };
    const auto changed = std::chrono::steady_clock::now();
    loop.setPeriod(std::chrono::milliseconds(1));
    REQUIRE(waitForSteps(10), "shortening period wakes the sleeping loop immediately");
    REQUIRE((std::chrono::steady_clock::now() - changed < std::chrono::seconds(1)));

    // Zero period runs without waiting; re-pausing stops automatic steps.
    loop.setPeriod(Tasks::Loop::Duration::zero());
    const uint64_t beforeUnlimited = loop.steps();
    REQUIRE(waitForSteps(beforeUnlimited + 50), "zero period runs unlimited steps");
    loop.setPaused(true);
    commands.call([] {}); // wait until the owner finishes any in-flight step and returns to the pause wait
    const uint64_t atPause = loop.steps();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    REQUIRE((loop.steps() == atPause), "pausing stops further automatic steps");
}
