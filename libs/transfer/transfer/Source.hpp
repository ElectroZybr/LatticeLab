#pragma once

#include "SourceAPI.hpp"
#include "BufferPool.hpp"
#include <mutex>

namespace Transfer {

// Publication is serialized by the owning service; readers use immutable snapshots.
// The bounded journal contains metadata only, never old allocations.
class Source final : public SourceAPI {
public:
    explicit Source(DatasetId dataset, std::size_t journalLimit = 64, std::size_t bufferCapacity = 0);
    Source(DatasetId dataset, StorageProviderAPI& provider, Layout layout, PoolLimits limits = {},
           std::size_t journalLimit = 64);
    ~Source();
    class Write {
    public:
        Write(Write&&) noexcept = default;
        Write& operator=(Write&&) noexcept = default;
        WriteLease& lease() { return lease_; }
        Snapshot publish(Changes changes = Changes::full(), Completion produced = {});

    private:
        Write(Source& source, WriteLease lease)
            : source_(&source), lease_(std::move(lease)), lifetime_(source.lifetime_) {}
        Source* source_;
        WriteLease lease_;
        std::weak_ptr<int> lifetime_;
        friend class Source;
    };

    DatasetId dataset() const override { return dataset_; }
    std::optional<Write> write();
    Completion whenWritable() const;
    PoolStats poolStats() const;
    std::size_t bufferCapacity() const override;
    void setBufferCapacityHint(std::size_t buffers);
    Subscription subscribe(std::function<void()> changed) override;
    void close();
    bool isClosed() const override;
    std::exception_ptr observerError() const;
    Snapshot publish(WriteLease write, Changes changes = Changes::full(), Completion produced = {});
    std::optional<Snapshot> latest() const override;
    // Drops only the source-owned cached latest snapshot (optionally only if it resides in `domain`)
    // so a 1-buffer pool can reuse its slot.
    bool retireLatest(std::optional<DomainId> domain = std::nullopt);
    // Releases source-owned latest snapshot only when `target` and `latest_` are the sole references.
    bool releaseLatestIfUnique(const Snapshot& target);
    ChangePlan changesSince(Stamp base, const Snapshot& target) const override;

private:
    DatasetId dataset_;
    mutable std::mutex mutex_;
    std::optional<Snapshot> latest_;
    struct Head {
        Stamp stamp;
        Layout layout;
        Completion produced;
    };

    std::optional<Head> head_;
    Detail::Journal journal_;
    std::unique_ptr<BufferPool> pool_;
    std::size_t bufferCapacityHint_{};
    std::vector<std::weak_ptr<Async::Observer>> observers_;
    bool closed_{};
    std::exception_ptr observerError_;
    std::shared_ptr<int> lifetime_{std::make_shared<int>(0)};
    void notify();
};
}
