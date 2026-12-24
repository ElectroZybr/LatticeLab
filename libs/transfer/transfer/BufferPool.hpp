#pragma once

#include "Storage.hpp"
#include "Types.hpp"
#include <limits>
#include <optional>

namespace Transfer {
struct PoolLimits {
    std::size_t buffers{2};
    std::uint64_t bytes{std::numeric_limits<std::uint64_t>::max()};
};

struct PoolStats {
    std::size_t allocated{}, free{};
    std::uint64_t bytes{}, allocations{}, reuses{};
};

namespace Detail {
struct PoolState;
}

// Fixed layout in this first implementation; limits include idle AND leased storage.
// Leases may outlive the pool: returning to a closed pool just frees the allocation.
class BufferPool {
public:
    BufferPool(StorageProviderAPI& provider, Layout layout, PoolLimits limits = {});
    ~BufferPool();
    BufferPool(const BufferPool&) = delete;
    BufferPool& operator=(const BufferPool&) = delete;
    std::optional<WriteLease> acquire();
    Completion available() const; // level-triggered hint; acquire may race another writer
    PoolStats stats() const;
    PoolLimits limits() const;
    void setLimits(PoolLimits limits);
    void releaseIdle();
    void close();
    Layout layout() const;
    bool owns(const WriteLease& write) const;
    std::size_t capacity() const;

private:
    std::shared_ptr<Detail::PoolState> state_;
};
}
