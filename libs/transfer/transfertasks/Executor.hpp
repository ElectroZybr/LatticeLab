#pragma once

#include <transfer/Executor.hpp>
#include <tasks/Queue.hpp>
#include <atomic>
#include <chrono>

namespace Transfer::Tasks {
// The queue, adapter and its owner must outlive all Links until drain. Close this
// adapter only after those drains; it does not own or stop the application's queue.
// progress() runs what has arrived, on the calling thread: the one serving the queue.
class Executor final : public ExecutorAPI, public ProgressAPI {
public:
    explicit Executor(::Tasks::Queue& queue) : queue_(queue) {}
    bool post(std::function<void()> work) override {
        if (closed_.load()) return false;
        queue_.post(std::move(work));
        return true;
    }
    void progress() override {
        queue_.runUntil(std::chrono::steady_clock::now(), [] { return false; });
    }
    void close() { closed_.store(true); }

private:
    ::Tasks::Queue& queue_;
    std::atomic<bool> closed_{};
};
}
