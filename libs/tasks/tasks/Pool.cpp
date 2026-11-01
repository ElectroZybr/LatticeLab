#include "Pool.hpp"

#include <oneapi/tbb/parallel_for.h>
#include <oneapi/tbb/partitioner.h>
#include <oneapi/tbb/task_arena.h>

namespace Tasks {

// One slot is the caller's: `threads` in all.
struct Pool::Arena {
    explicit Arena(size_t threads) : arena(int(threads), 1) {}
    tbb::task_arena arena;
};

Pool::Pool(size_t threads, size_t cores)
    : threads_(std::max<size_t>(threads, 1)), cores_(cores ? std::min(cores, threads_) : threads_),
      arena_(std::make_unique<Arena>(threads_)) {}

Pool::~Pool() = default;

void Pool::run(size_t parts, void* self, void (*part)(void*, size_t)) {
    arena_->arena.execute([&] {
        tbb::parallel_for(
            size_t(0), parts, size_t(1), [&](size_t index) { part(self, index); }, tbb::simple_partitioner{});
    });
}
}
