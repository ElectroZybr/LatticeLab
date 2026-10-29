#include "Transfer.hpp"
#include "detail/Observer.hpp"

#include <Lattice/tools/Exception.hpp>
#include <algorithm>
#include <atomic>
#include <limits>
#include <random>
#include <utility>

namespace Transfer {
using Error = Lattice::Exception<Source>;
namespace Detail {
struct CompletionState {
    std::mutex mutex;
    Completion::Status status{Completion::Status::Pending};
    std::exception_ptr error, observerError;
    std::vector<std::weak_ptr<Observer>> observers;
    std::size_t sweepAt{64};
    std::vector<std::shared_ptr<const void>> pins;
};

struct SnapshotState {
    Stamp stamp;
    std::shared_ptr<const StorageAPI> storage;
    Completion produced;
};

static void notify(std::shared_ptr<CompletionState> state, const std::shared_ptr<Observer>& observer) {
    std::function<void()> callback;
    {
        std::lock_guard lock(observer->mutex);
        callback = std::move(observer->callback);
    }
    if (!callback) return;
    try {
        callback();
    } catch (...) {
        std::lock_guard lock(state->mutex);
        if (!state->observerError) state->observerError = std::current_exception();
    }
}
}

DatasetId uniqueDataset() {
    static const std::uint64_t process = [] {
        std::random_device random;
        return (std::uint64_t(random()) << 32 | random()) | 1;
    }();
    static std::atomic<std::uint64_t> next{1};
    return {process, next.fetch_add(1)};
}

void Layout::validate() const {
    if (!alignment || (alignment & (alignment - 1))) throw Error("Alignment must be a nonzero power of two");
}
RangeSet::RangeSet(std::uint64_t extent, std::span<const ByteRange> ranges) {
    ranges_.reserve(ranges.size());
    for (auto r : ranges) {
        if (r.offset > extent || r.size > extent - r.offset) throw Error("Byte range exceeds storage extent");
        if (r.size) ranges_.push_back(r);
    }
    std::ranges::sort(ranges_, {}, &ByteRange::offset);
    std::size_t count = 0;
    for (auto r : ranges_) {
        if (count && r.offset <= ranges_[count - 1].offset + ranges_[count - 1].size) {
            auto& last = ranges_[count - 1];
            last.size = std::max(last.offset + last.size, r.offset + r.size) - last.offset;
        } else
            ranges_[count++] = r;
    }
    ranges_.resize(count);
}
std::uint64_t RangeSet::bytes() const {
    std::uint64_t result = 0;
    for (auto r : ranges_) result += r.size;
    return result;
}
Subscription::Subscription(std::shared_ptr<Detail::Observer> observer) : observer_(std::move(observer)) {}
Subscription& Subscription::operator=(Subscription&& other) noexcept {
    if (this != &other) {
        reset();
        observer_ = std::move(other.observer_);
    }
    return *this;
}
Subscription::~Subscription() { reset(); }
void Subscription::reset() {
    auto observer = std::move(observer_);
    if (!observer) return;
    std::function<void()> removed;
    {
        std::lock_guard lock(observer->mutex);
        removed = std::move(observer->callback);
    }
}
Completion::Completion() : state_(std::make_shared<Detail::CompletionState>()) { state_->status = Status::Ready; }
Completion::Completion(std::shared_ptr<Detail::CompletionState> state) : state_(std::move(state)) {}
Completion::Status Completion::status() const {
    std::lock_guard lock(state_->mutex);
    return state_->status;
}
void Completion::requireReady() const {
    std::exception_ptr error;
    {
        std::lock_guard lock(state_->mutex);
        if (state_->status == Status::Pending) throw Error("Producer is still pending");
        error = state_->error;
    }
    if (error) std::rethrow_exception(error);
}
Subscription Completion::subscribe(std::function<void()> callback) const {
    if (!callback) throw Error("Empty completion callback");
    auto observer = std::make_shared<Detail::Observer>();
    observer->callback = std::move(callback);
    bool notify;
    {
        std::lock_guard lock(state_->mutex);
        notify = state_->status != Status::Pending;
        if (!notify) {
            // Cancelled subscriptions must not grow a long-lived pending event indefinitely.
            if (state_->observers.size() >= state_->sweepAt) {
                std::erase_if(state_->observers, [](const auto& p) { return p.expired(); });
                state_->sweepAt = std::max(std::size_t{64}, state_->observers.size() * 2);
            }
            state_->observers.push_back(observer);
        }
    }
    if (notify) Detail::notify(state_, observer);
    return Subscription{std::move(observer)};
}
std::exception_ptr Completion::observerError() const {
    std::lock_guard lock(state_->mutex);
    return state_->observerError;
}
void Completion::retain(std::shared_ptr<const void> pin) const {
    std::lock_guard lock(state_->mutex);
    if (state_->status == Status::Pending) state_->pins.push_back(std::move(pin));
}
CompletionSource::CompletionSource()
    : state_(std::make_shared<Detail::CompletionState>()),
      abandoned_(std::make_exception_ptr(Error("Producer abandoned completion"))) {}
CompletionSource::~CompletionSource() { finish(abandoned_); }
Completion CompletionSource::completion() const { return Completion{state_}; }
bool CompletionSource::succeed() { return finish({}); }
bool CompletionSource::fail(std::exception_ptr error) {
    if (!error) throw Error("Failure requires an exception");
    return finish(std::move(error));
}
bool CompletionSource::finish(std::exception_ptr error) {
    // A callback may release the object that owns this CompletionSource.
    const auto state = state_;
    std::vector<std::weak_ptr<Detail::Observer>> observers;
    std::vector<std::shared_ptr<const void>> pins;
    {
        std::lock_guard lock(state->mutex);
        if (state->status != Completion::Status::Pending) return false;
        state->error = error;
        state->status = error ? Completion::Status::Failed : Completion::Status::Ready;
        observers.swap(state->observers);
        pins.swap(state->pins);
    }
    // Never destroy backend resources or user callbacks under the completion lock.
    pins.clear();
    for (const auto& weak : observers)
        if (auto observer = weak.lock()) Detail::notify(state, observer);
    return true;
}
StorageAPI::StorageAPI(DomainId domain, Layout layout) : domain_(domain), layout_(layout) {
    layout.validate();
    if (!domain.value) throw Error("Zero domain identity");
}
WriteLease::WriteLease(std::unique_ptr<StorageAPI> storage) : storage_(std::move(storage)) {
    if (!storage_) throw Error("Empty write lease");
}
WriteLease::WriteLease(std::shared_ptr<StorageAPI> storage, Pooled, const void* pool)
    : storage_(std::move(storage)), poolIdentity_(pool) {}
StorageAPI& WriteLease::storage() const {
    if (!storage_) throw Error("Consumed write lease");
    return *storage_;
}
ReadLease::ReadLease(std::shared_ptr<const Detail::SnapshotState> state) : state_(std::move(state)) {}
const StorageAPI& ReadLease::storage() const {
    if (!state_) throw Error("Released read lease");
    return *state_->storage;
}
Stamp ReadLease::stamp() const {
    if (!state_) throw Error("Released read lease");
    return state_->stamp;
}
Snapshot ReadLease::snapshot() const {
    if (!state_) throw Error("Released read lease");
    return Snapshot{state_};
}
void ReadLease::releaseAfter(const Completion& consumed) {
    if (!state_) throw Error("Released read lease");
    consumed.retain(state_);
    state_.reset();
}
Snapshot::Snapshot(std::shared_ptr<const Detail::SnapshotState> state) : state_(std::move(state)) {}
Stamp Snapshot::stamp() const { return state_->stamp; }
Layout Snapshot::layout() const { return state_->storage->layout(); }
DomainId Snapshot::domain() const { return state_->storage->domain(); }
Completion Snapshot::produced() const { return state_->produced; }
const StorageAPI& Snapshot::storage() const { return *state_->storage; }
ReadLease Snapshot::read() const {
    state_->produced.requireReady();
    return ReadLease{state_};
}
Candidate::Candidate(const Snapshot& target, WriteLease destination)
    : stamp_(target.stamp()), destination_(std::move(destination)) {
    if (destination_.storage().layout() != target.layout())
        throw Error("Candidate layout differs from source snapshot");
}
Candidate::Candidate(const Snapshot& target, const Projection& projection, WriteLease destination)
    : stamp_(target.stamp()), destination_(std::move(destination)) {
    if (destination_.storage().layout() != projection.layout(target.layout()))
        throw Error("Candidate layout differs from the projection of the source snapshot");
}
StorageAPI& Candidate::storage() const { return destination_.storage(); }
Snapshot Candidate::seal(Completion produced) && {
    destination_.storage(); // reject a consumed candidate before creating a snapshot
    std::shared_ptr<const StorageAPI> storage{std::move(destination_.storage_)};
    produced.retain(storage);
    return Snapshot{std::make_shared<Detail::SnapshotState>(stamp_, std::move(storage), std::move(produced))};
}
Changes Changes::since(Stamp base, std::vector<ByteRange> ranges) { return {base, std::move(ranges)}; }
Projection::Projection(std::vector<ByteRange> parts) {
    if (parts.empty()) throw Error("A projection needs at least one part");
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto part = parts[i];
        if (!part.size) throw Error("Empty projection part");
        if (part.offset > std::numeric_limits<std::uint64_t>::max() - part.size)
            throw Error("Projection part overflows");
        if (i && part.offset < parts[i - 1].offset + parts[i - 1].size)
            throw Error("Projection parts must be disjoint and in source order");
        // Parts that touch in the source touch at the reader too: one part.
        if (!parts_.empty() && parts_.back().offset + parts_.back().size == part.offset)
            parts_.back().size += part.size;
        else {
            starts_.push_back(bytes_);
            parts_.push_back(part);
        }
        bytes_ += part.size;
    }
}
Layout Projection::layout(const Layout& source) const {
    const auto last = parts_.back();
    if (last.offset + last.size > source.bytes) throw Error("Projection exceeds the source layout");
    std::uint64_t schema = source.schema ^ 0x9e3779b97f4a7c15;
    for (const auto part : parts_)
        for (const auto value : {part.offset, part.size}) schema = (schema ^ value) * 0x100000001b3;
    return {bytes_, source.alignment, schema};
}
std::vector<ByteRange> Projection::select(std::span<const ByteRange> source) const {
    std::vector<ByteRange> selected;
    std::size_t k = 0;
    for (const auto range : source) {
        const auto rangeEnd = range.offset + range.size;
        while (k < parts_.size() && parts_[k].offset + parts_[k].size <= range.offset) ++k;
        for (auto j = k; j < parts_.size() && parts_[j].offset < rangeEnd; ++j) {
            const auto begin = std::max(range.offset, parts_[j].offset);
            const auto end = std::min(rangeEnd, parts_[j].offset + parts_[j].size);
            if (begin < end) selected.push_back({begin, end - begin});
        }
    }
    return selected;
}
std::uint64_t Projection::place(ByteRange source) const {
    const auto after = std::ranges::upper_bound(parts_, source.offset, {}, &ByteRange::offset);
    if (after == parts_.begin()) throw Error("Range is outside the projection");
    const auto k = std::size_t(after - parts_.begin()) - 1;
    if (source.offset + source.size > parts_[k].offset + parts_[k].size)
        throw Error("Range crosses the end of a projection part");
    return starts_[k] + (source.offset - parts_[k].offset);
}
std::vector<ByteRange> Projection::placed(std::span<const ByteRange> source) const {
    auto ranges = select(source);
    for (auto& range : ranges) range.offset = place(range);
    return ranges;
}
Source::Source(DatasetId dataset, std::size_t journalLimit) : dataset_(dataset), journal_(journalLimit) {
    if (dataset == DatasetId{}) throw Error("Zero dataset identity");
}
Source::Source(DatasetId dataset, StorageProviderAPI& provider, Layout layout, PoolLimits limits,
               std::size_t journalLimit)
    : Source(dataset, journalLimit) {
    pool_ = std::make_unique<BufferPool>(provider, layout, limits);
}
Source::~Source() { close(); }
Snapshot Source::Write::publish(Changes changes, Completion produced) {
    if (lifetime_.expired()) throw Error("Write owner no longer exists");
    return source_->publish(std::move(lease_), std::move(changes), std::move(produced));
}
std::optional<Source::Write> Source::tryWrite() {
    if (!pool_) throw Error("Source has no managed pool");
    if (isClosed()) return {};
    if (auto write = pool_->tryAcquire()) return Write{*this, std::move(*write)};
    std::optional<Snapshot> retired;
    {
        std::lock_guard lock(mutex_);
        retired.swap(latest_);
    }
    // Withdraw source-owned caches, never externally pinned snapshots/readers.
    // The publication counter lives in head_, independently of this cache.
    if (retired) {
        retired.reset();
        notify();
    }
    if (auto write = pool_->tryAcquire()) return Write{*this, std::move(*write)};
    return {};
}
Completion Source::whenWritable() const {
    if (!pool_) throw Error("Source has no managed pool");
    return pool_->available();
}
PoolStats Source::poolStats() const {
    if (!pool_) throw Error("Source has no managed pool");
    return pool_->stats();
}
std::size_t Source::bufferCapacity() const { return pool_ ? pool_->capacity() : 0; }
Subscription Source::subscribe(std::function<void()> changed) {
    if (!changed) throw Error("Empty source callback");
    auto observer = std::make_shared<Detail::Observer>();
    observer->callback = std::move(changed);
    std::lock_guard lock(mutex_);
    if (closed_) throw Error("Source closed");
    std::erase_if(observers_, [](const auto& p) { return p.expired(); });
    observers_.push_back(observer);
    return Subscription{std::move(observer)};
}
void Source::notify() {
    std::vector<std::weak_ptr<Detail::Observer>> observers;
    {
        std::lock_guard lock(mutex_);
        observers = observers_;
    }
    for (const auto& weak : observers)
        if (auto observer = weak.lock()) {
            if (auto error = Detail::invoke(observer)) {
                std::lock_guard lock(mutex_);
                observerError_ = error;
            }
        }
}
bool Source::isClosed() const {
    std::lock_guard lock(mutex_);
    return closed_;
}
std::exception_ptr Source::observerError() const {
    std::lock_guard lock(mutex_);
    return observerError_;
}
void Source::close() {
    std::optional<Snapshot> retired;
    {
        std::lock_guard lock(mutex_);
        if (closed_) return;
        closed_ = true;
        retired.swap(latest_);
    }
    if (pool_) pool_->close();
    retired.reset();
    notify();
}
Snapshot Source::publish(WriteLease write, Changes changes, Completion produced) {
    const auto layout = write.storage().layout();
    if (pool_ && layout != pool_->layout()) throw Error("Managed source layout is fixed");
    if (pool_ && !pool_->owns(write)) throw Error("Managed source requires a lease from its own pool");
    RangeSet ranges(layout.bytes, changes.ranges);
    std::unique_lock lock(mutex_);
    if (closed_) throw Error("Source closed");
    Version version{1, 1};
    if (head_) {
        version = head_->stamp.version;
        auto& counter = layout == head_->layout ? version.revision : version.epoch;
        if (counter == std::numeric_limits<std::uint64_t>::max()) throw Error("Version exhausted");
        ++counter;
        if (layout != head_->layout) version.revision = 1;
    }
    if (changes.base) {
        if (!head_ || *changes.base != head_->stamp || layout != head_->layout)
            throw Error("Dirty ranges require the latest stamp and the same layout");
        head_->produced.requireReady();
    } else if (!changes.ranges.empty())
        throw Error("Dirty ranges require a base stamp");
    const Stamp stamp{dataset_, version};
    std::shared_ptr<const StorageAPI> storage{std::move(write.storage_)};
    produced.retain(storage);
    Snapshot snapshot{std::make_shared<Detail::SnapshotState>(stamp, std::move(storage), std::move(produced))};
    journal_.record(stamp, changes.base, std::move(ranges));
    std::optional<Snapshot> retired;
    retired.swap(latest_);
    head_ = Head{stamp, layout, snapshot.produced()};
    latest_ = snapshot;
    lock.unlock();
    retired.reset();
    notify();
    return snapshot;
}
std::optional<Snapshot> Source::latest() const {
    std::lock_guard lock(mutex_);
    return latest_;
}
ChangePlan Source::changesSince(Stamp base, const Snapshot& target) const {
    std::lock_guard lock(mutex_);
    return journal_.since(dataset_, base, target);
}
namespace Detail {
void Journal::record(Stamp target, std::optional<Stamp> base, RangeSet ranges) {
    entries_.push_back({target, base, std::move(ranges)});
    while (entries_.size() > limit_) entries_.pop_front();
}
ChangePlan Journal::since(DatasetId dataset, Stamp base, const Snapshot& target) const {
    if (target.stamp().dataset != dataset) throw Error("Target belongs to another dataset");
    const auto extent = target.layout().bytes;
    const auto full = [&] {
        const ByteRange range{0, extent};
        return ChangePlan{true, RangeSet{extent, std::span{&range, 1}}};
    };
    if (base == target.stamp()) return {false, RangeSet{extent, {}}};
    if (base.dataset != dataset || base.version.epoch != target.stamp().version.epoch ||
        base.version > target.stamp().version)
        return full();
    std::vector<ByteRange> ranges;
    auto current = base;
    for (const auto& entry : entries_) {
        if (entry.target.version <= current.version) continue;
        if (entry.target.version > target.stamp().version) break;
        if (entry.base != current) return full();
        auto next = entry.ranges.ranges();
        ranges.insert(ranges.end(), next.begin(), next.end());
        current = entry.target;
    }
    if (current != target.stamp()) return full();
    return {false, RangeSet{extent, ranges}};
}
}
Replica::Replica(DatasetId dataset, DomainId domain, std::size_t journalLimit)
    : dataset_(dataset), domain_(domain), journal_(journalLimit) {
    if (dataset == DatasetId{} || !domain.value) throw Error("Zero replica identity");
}
Replica::Replica(DatasetId dataset, StorageProviderAPI& provider, PoolLimits limits, std::size_t journalLimit)
    : Replica(dataset, provider.domain(), journalLimit) {
    if (!limits.buffers) throw Error("Replica requires a nonzero buffer limit");
    provider_ = &provider;
    limits_ = limits;
}
Replica::~Replica() { close(); }
StorageProviderAPI& Replica::provider() const {
    if (!provider_) throw Error("Replica has no storage provider");
    return *provider_;
}
Replica::Result Replica::publish(const Snapshot& candidate, Changes changes) {
    if (candidate.stamp().dataset != dataset_ || candidate.domain() != domain_)
        throw Error("Replica dataset or domain mismatch");
    if (candidate.produced().status() == Completion::Status::Pending) return Result::NotReady;
    candidate.produced().requireReady();
    const auto layout = candidate.layout();
    RangeSet ranges(layout.bytes, changes.ranges);
    std::unique_lock lock(mutex_);
    if (closed_) throw Error("Replica closed");
    if (visible_) {
        if (candidate.stamp() == visible_->stamp()) return Result::Unchanged;
        if (candidate.stamp().version < visible_->stamp().version) return Result::Outdated;
    }
    if (changes.base) {
        if (!visible_ || *changes.base != visible_->stamp() || layout != visible_->layout())
            throw Error("Replica changes require the visible stamp and the same layout");
    } else if (!changes.ranges.empty())
        throw Error("Dirty ranges require a base stamp");
    journal_.record(candidate.stamp(), changes.base, std::move(ranges));
    std::optional<Snapshot> retired;
    retired.swap(visible_);
    visible_ = candidate;
    lock.unlock();
    retired.reset();
    notify();
    return Result::Published;
}
void Replica::clear() {
    std::optional<Snapshot> retired;
    {
        std::lock_guard lock(mutex_);
        retired.swap(visible_);
    }
    if (!retired) return;
    retired.reset();
    notify();
}
void Replica::close() {
    std::optional<Snapshot> retired;
    std::shared_ptr<BufferPool> pool;
    {
        std::lock_guard lock(mutex_);
        if (closed_) return;
        closed_ = true;
        retired.swap(visible_);
        pool = pool_;
    }
    if (pool) pool->close();
    retired.reset();
    notify();
}
bool Replica::isClosed() const {
    std::lock_guard lock(mutex_);
    return closed_;
}
std::optional<ReadLease> Replica::tryRead() const {
    std::lock_guard lock(mutex_);
    if (!visible_) return std::nullopt;
    return visible_->read();
}
std::optional<Snapshot> Replica::latest() const {
    std::lock_guard lock(mutex_);
    return visible_;
}
ChangePlan Replica::changesSince(Stamp base, const Snapshot& target) const {
    std::lock_guard lock(mutex_);
    return journal_.since(dataset_, base, target);
}
Subscription Replica::subscribe(std::function<void()> changed) {
    if (!changed) throw Error("Empty replica callback");
    auto observer = std::make_shared<Detail::Observer>();
    observer->callback = std::move(changed);
    std::lock_guard lock(mutex_);
    if (closed_) throw Error("Replica closed");
    std::erase_if(observers_, [](const auto& p) { return p.expired(); });
    observers_.push_back(observer);
    return Subscription{std::move(observer)};
}
void Replica::notify() {
    std::vector<std::weak_ptr<Detail::Observer>> observers;
    {
        std::lock_guard lock(mutex_);
        observers = observers_;
    }
    for (const auto& weak : observers)
        if (auto observer = weak.lock())
            if (auto error = Detail::invoke(observer)) {
                std::lock_guard lock(mutex_);
                observerError_ = error;
            }
}
std::exception_ptr Replica::observerError() const {
    std::lock_guard lock(mutex_);
    return observerError_;
}
std::optional<WriteLease> Replica::tryAcquire(Layout layout) {
    auto& provider = this->provider();
    std::shared_ptr<BufferPool> pool, retired;
    {
        std::lock_guard lock(mutex_);
        if (closed_) return {};
        // A new layout gets a new pool. The old one closes: its allocations still held by
        // readers are freed when they let go, not reused. Limits apply per layout.
        if (!pool_ || pool_->layout() != layout) {
            retired = std::exchange(pool_, std::make_shared<BufferPool>(provider, layout, limits_));
        }
        pool = pool_;
    }
    if (retired) retired->close();
    return pool->tryAcquire();
}
Completion Replica::available() const {
    std::lock_guard lock(mutex_);
    return pool_ ? pool_->available() : Completion{};
}
std::size_t Replica::bufferCapacity() const {
    std::lock_guard lock(mutex_);
    return pool_ ? pool_->capacity() : 0;
}
PoolStats Replica::poolStats() const {
    std::lock_guard lock(mutex_);
    return pool_ ? pool_->stats() : PoolStats{};
}
}
