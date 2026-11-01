#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "Pool.hpp"

namespace Tasks {

class Team {
public:
    explicit Team(Pool& pool, uint32_t workers = 0, uint32_t grain = 16384)
        : workers(workers), grain(grain), pool_(&pool) {}

    uint32_t workers;
    uint32_t grain;

    Pool& pool() const noexcept { return *pool_; }
    size_t threadsFor(size_t rows, size_t rowCost = 1) const noexcept {
        const size_t chosen = workers ? std::min<size_t>(workers, pool_->threads()) : pool_->cores();
        return std::clamp<size_t>(rows * std::max<size_t>(rowCost, 1) / std::max<size_t>(grain, 1), 1,
                                  std::min(chosen, std::max<size_t>(rows, 1)));
    }

    template<class Kernel>
    void forRows(size_t rows, Kernel&& kernel) const {
        forRows(rows, 1, std::forward<Kernel>(kernel));
    }
    template<class Kernel>
    void forRows(size_t rows, size_t rowCost, Kernel&& kernel) const {
        const size_t threads = threadsFor(rows, rowCost);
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
