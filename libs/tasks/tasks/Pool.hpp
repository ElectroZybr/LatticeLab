#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace Tasks {

/// Threads that run the partitions of one job at a time: a kernel over rows
/// [begin, end) — the shape every CPU kernel has ("kernel per partition"). The caller
/// runs a partition itself; the pool's threads run the rest. One job at a time: jobs
/// from several threads are serialized. The threads start once and sleep between jobs;
/// with `spin` they first poll for the next job that long, so jobs in quick succession
/// (the stages of one step) skip the wake-up.
class Pool final {
public:
    /// `threads` in all, the caller included (the pool starts threads − 1). `cores` — how many
    /// of them run on cores of their own (0 — all); the rest share a core with another
    /// (simultaneous multithreading) and add little to work that streams memory.
    explicit Pool(size_t threads = std::max(1u, std::thread::hardware_concurrency()),
                  std::chrono::microseconds spin = {}, size_t cores = 0)
        : spin_(spin), cores_(cores ? std::min(cores, std::max<size_t>(threads, 1)) : std::max<size_t>(threads, 1)) {
        for (size_t i = 1; i < threads; ++i) threads_.emplace_back([this, i] { serve(i); });
    }

    ~Pool() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
            generation_.fetch_add(1, std::memory_order_release);
        }
        wake_.notify_all();
        for (auto& thread : threads_) thread.join();
    }

    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;

    size_t threads() const noexcept { return threads_.size() + 1; }
    size_t cores() const noexcept { return cores_; }
    std::chrono::microseconds spin() const noexcept { return spin_; }

    /// Split [0, rows) into at most `workers` contiguous partitions (whole multiples of
    /// `grain` rows but the last) and run `kernel(begin, end)` on them in parallel;
    /// returns when all are done. The first exception of a kernel is rethrown here.
    template<class Kernel>
    void forPartitions(size_t rows, size_t workers, Kernel&& kernel, size_t grain = 64) {
        if (rows == 0) return;
        workers = std::clamp<size_t>(workers, 1, threads());
        const size_t grains = (rows + grain - 1) / grain;
        const size_t chunk = ((grains + workers - 1) / workers) * grain;
        const size_t parts = (rows + chunk - 1) / chunk;
        if (parts == 1) {
            kernel(size_t(0), rows);
            return;
        }

        std::lock_guard serial(job_);
        auto run = [&](size_t part) {
            const size_t begin = part * chunk;
            const size_t end = std::min(rows, begin + chunk);
            try {
                kernel(begin, end);
            } catch (...) {
                std::lock_guard lock(mutex_);
                if (!error_) error_ = std::current_exception();
            }
        };
        {
            std::lock_guard lock(mutex_);
            task_ = {&run, [](void* self, size_t part) { (*static_cast<decltype(run)*>(self))(part); }};
            parts_ = parts;
            remaining_.store(parts - 1, std::memory_order_relaxed);
            error_ = nullptr;
            generation_.fetch_add(1, std::memory_order_release);
        }
        wake_.notify_all();
        run(0);
        if (!poll([&] { return remaining_.load(std::memory_order_acquire) == 0; })) {
            std::unique_lock lock(mutex_);
            done_.wait(lock, [&] { return remaining_.load(std::memory_order_acquire) == 0; });
        }
        {
            std::lock_guard lock(mutex_);
            task_ = {};
        }
        if (error_) std::rethrow_exception(std::exchange(error_, nullptr));
    }

private:
    struct Task {
        void* self = nullptr;
        void (*call)(void*, size_t) = nullptr;
    };

    /// Polls `ready` for the spin time; false when it is still not ready.
    template<class Ready>
    bool poll(Ready&& ready) const {
        if (spin_.count() <= 0) return ready();
        const auto until = std::chrono::steady_clock::now() + spin_;
        do {
            for (int i = 0; i < 64; ++i) {
                if (ready()) return true;
#if defined(__x86_64__) || defined(__i386__)
                __builtin_ia32_pause();
#elif defined(__aarch64__)
                asm volatile("yield");
#endif
            }
        } while (std::chrono::steady_clock::now() < until);
        return ready();
    }

    void serve(size_t index) {
        uint64_t seen = 0;
        while (true) {
            poll([&] { return generation_.load(std::memory_order_acquire) != seen; });
            Task task;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] { return generation_.load(std::memory_order_acquire) != seen; });
                seen = generation_.load(std::memory_order_acquire);
                if (stop_) return;
                if (index >= parts_) continue; // fewer partitions than threads: this one sits out
                task = task_;
            }
            task.call(task.self, index);
            if (remaining_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                std::lock_guard lock(mutex_);
                done_.notify_one();
            }
        }
    }

    std::vector<std::thread> threads_;
    std::chrono::microseconds spin_;
    size_t cores_;
    std::mutex job_; // one job at a time
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    Task task_;
    size_t parts_ = 0;
    std::atomic<size_t> remaining_{0};
    std::atomic<uint64_t> generation_{0};
    bool stop_ = false;
    std::exception_ptr error_;
};

}
