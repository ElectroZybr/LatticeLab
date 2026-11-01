#pragma once

#include <algorithm>
#include <cstddef>
#include <memory>
#include <thread>

namespace Tasks {

/// Threads that run the partitions of a job: a kernel over rows [begin, end) — the shape
/// every CPU kernel has ("kernel per partition"). An arena of oneTBB: the caller runs
/// partitions itself, the arena's threads take the rest; jobs from several threads and
/// jobs inside a partition run side by side.
class Pool final {
public:
    /// `threads` in all, the caller included. `cores` — how many of them run on cores of
    /// their own (0 — all); the rest share a core with another (simultaneous
    /// multithreading) and add little to work that streams memory.
    explicit Pool(size_t threads = std::max(1u, std::thread::hardware_concurrency()), size_t cores = 0);
    ~Pool();

    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;

    size_t threads() const noexcept { return threads_; }
    size_t cores() const noexcept { return cores_; }

    /// Split [0, rows) into at most `workers` contiguous partitions (whole multiples of
    /// `grain` rows but the last) and run `kernel(begin, end)` on them in parallel;
    /// returns when all are done. The first exception of a kernel is rethrown here, after the
    /// partitions already running end; those not yet started are skipped.
    template<class Kernel>
    void forPartitions(size_t rows, size_t workers, Kernel&& kernel, size_t grain = 64) {
        if (rows == 0) return;
        workers = std::clamp<size_t>(workers, 1, threads_);
        const size_t grains = (rows + grain - 1) / grain;
        const size_t chunk = ((grains + workers - 1) / workers) * grain;
        const size_t parts = (rows + chunk - 1) / chunk;
        if (parts == 1) {
            kernel(size_t(0), rows);
            return;
        }
        auto part = [&](size_t index) { kernel(index * chunk, std::min(rows, (index + 1) * chunk)); };
        run(parts, &part, [](void* self, size_t index) { (*static_cast<decltype(part)*>(self))(index); });
    }

private:
    /// part(self, i) for every i < parts on the arena's threads; out of line, so a kernel
    /// that runs on one partition does not carry the arena.
    void run(size_t parts, void* self, void (*part)(void*, size_t));

    struct Arena;
    size_t threads_;
    size_t cores_;
    std::unique_ptr<Arena> arena_;
};

}
