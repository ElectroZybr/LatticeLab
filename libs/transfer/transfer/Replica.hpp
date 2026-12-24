#pragma once

#include "SourceAPI.hpp"
#include "BufferPool.hpp"
#include <mutex>

namespace Transfer {
// A Dataset placed in one domain: the visible version, published atomically, the journal
// of delivered changes, and the destination buffers a Link fills. It keeps the stamps of
// the Source, so the next Link follows it like a Source. Older and pending candidates
// never replace the visible version.
class Replica final : public SourceAPI {
public:
    enum class Result { Published, Unchanged, Outdated, NotReady };
    // Without a provider: externally placed candidates only, no buffers for a Link.
    Replica(DatasetId dataset, DomainId domain, std::size_t journalLimit = 64);
    Replica(DatasetId dataset, StorageProviderAPI& provider, PoolLimits limits = {}, std::size_t journalLimit = 64);
    ~Replica();
    Replica(const Replica&) = delete;
    Replica& operator=(const Replica&) = delete;

    DomainId domain() const { return domain_; }
    StorageProviderAPI& provider() const;
    // changes: relative to the visible version, or full.
    Result publish(const Snapshot& candidate, Changes changes = Changes::full());
    std::optional<ReadLease> read() const;
    void clear(); // withdraws the visible version; readers keep theirs
    void close();
    std::exception_ptr observerError() const;

    // One pool per layout; a new layout closes the previous pool.
    std::optional<WriteLease> acquire(Layout layout);
    Completion available() const;
    PoolStats poolStats() const;
    void setLimits(PoolLimits limits);
    void releaseIdle();

    DatasetId dataset() const override { return dataset_; }
    std::optional<Snapshot> latest() const override;
    ChangePlan changesSince(Stamp base, const Snapshot& target) const override;
    Subscription subscribe(std::function<void()> changed) override;
    bool isClosed() const override;
    std::size_t bufferCapacity() const override;

private:
    void notify();
    DatasetId dataset_;
    DomainId domain_;
    StorageProviderAPI* provider_{};
    PoolLimits limits_{};
    mutable std::mutex mutex_;
    std::optional<Snapshot> visible_;
    Detail::Journal journal_;
    std::shared_ptr<BufferPool> pool_;
    std::vector<std::weak_ptr<Async::Observer>> observers_;
    bool closed_{};
    std::exception_ptr observerError_;
};
}
