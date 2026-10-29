#pragma once

#include "Snapshot.hpp"
#include "BufferPool.hpp"
#include <deque>
#include <mutex>
#include <optional>

namespace Transfer {

struct Changes {
    std::optional<Stamp> base;
    std::vector<ByteRange> ranges;
    static Changes full() { return {}; }
    static Changes since(Stamp base, std::vector<ByteRange> ranges);
};

struct ChangePlan {
    bool full;
    RangeSet ranges;
};

// Publication is serialized by the owning service; readers use immutable snapshots.
// The bounded journal contains metadata only, never old allocations.
class Source {
public:
    explicit Source(DatasetId dataset, std::size_t journalLimit = 64);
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

    DatasetId dataset() const noexcept { return dataset_; }
    std::optional<Write> tryWrite();
    Completion whenWritable() const;
    PoolStats poolStats() const;
    std::size_t bufferCapacity() const;
    Subscription subscribe(std::function<void()> changed);
    void close();
    bool isClosed() const;
    std::exception_ptr observerError() const;
    Snapshot publish(WriteLease write, Changes changes = Changes::full(), Completion produced = {});
    std::optional<Snapshot> latest() const;
    ChangePlan changesSince(Stamp base, const Snapshot& target) const;

private:
    struct Entry {
        Stamp target;
        std::optional<Stamp> base;
        RangeSet ranges;
    };

    DatasetId dataset_;
    std::size_t journalLimit_;
    mutable std::mutex mutex_;
    std::optional<Snapshot> latest_;
    struct Head {
        Stamp stamp;
        Layout layout;
        Completion produced;
    };

    std::optional<Head> head_;
    std::deque<Entry> journal_;
    std::unique_ptr<BufferPool> pool_;
    std::vector<std::weak_ptr<Detail::Observer>> observers_;
    bool closed_{};
    std::exception_ptr observerError_;
    std::shared_ptr<int> lifetime_{std::make_shared<int>(0)};
    void notify();
};
}
