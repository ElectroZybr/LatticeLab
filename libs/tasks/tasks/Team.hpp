#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "Pool.hpp"

namespace Tasks {

/// The share of a pool one task runs on: how many of its threads split the task's rows.
/// `workers` is chosen by hand for now (0 — every thread of the pool); a scheduler will set
/// it later. Work too small to share runs on the calling thread alone: below `grain` rows
/// per thread the wake-up of other threads costs more than it saves.
class Team {
public:
    explicit Team(Pool& pool, uint32_t workers = 0, uint32_t grain = 4096)
        : workers(workers), grain(grain), pool_(&pool) {}

    uint32_t workers;
    uint32_t grain;

    Pool& pool() const noexcept { return *pool_; }
    /// Threads a task of `rows` rows runs on.
    size_t threadsFor(size_t rows) const noexcept {
        const size_t chosen = workers ? std::min<size_t>(workers, pool_->threads()) : pool_->threads();
        return std::clamp<size_t>(rows / std::max<size_t>(grain, 1), 1, chosen);
    }
    /// `kernel(begin, end)` over [0, rows): on the calling thread alone or split over the team.
    template<class Kernel>
    void forRows(size_t rows, Kernel&& kernel) const {
        const size_t threads = threadsFor(rows);
        if (threads <= 1) {
            if (rows) kernel(size_t(0), rows);
            return;
        }
        pool_->forPartitions(rows, threads, kernel);
    }

private:
    Pool* pool_;
};

}
