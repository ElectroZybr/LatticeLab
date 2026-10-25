#include "Transfer.hpp"

#include <Lattice/tools/Exception.hpp>
#include <algorithm>
#include <limits>
#include <utility>

namespace Transfer {
using Error = Lattice::Exception<Source>;
namespace Detail {
struct Observer {
    std::mutex mutex;
    std::function<void()> callback;
};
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
static void notify(std::shared_ptr<CompletionState> state,
                   const std::shared_ptr<Observer>& observer) {
    std::function<void()> callback;
    {
        std::lock_guard lock(observer->mutex);
        callback = std::move(observer->callback);
    }
    if (!callback) return;
    try { callback(); }
    catch (...) {
        std::lock_guard lock(state->mutex);
        if (!state->observerError) state->observerError = std::current_exception();
    }
}
}

void Layout::validate() const {
    if (!alignment || (alignment & (alignment - 1)))
        throw Error("Alignment must be a nonzero power of two");
}
RangeSet::RangeSet(std::uint64_t extent, std::span<const ByteRange> ranges) {
    ranges_.reserve(ranges.size());
    for (auto r : ranges) {
        if (r.offset > extent || r.size > extent - r.offset)
            throw Error("Byte range exceeds storage extent");
        if (r.size) ranges_.push_back(r);
    }
    std::ranges::sort(ranges_, {}, &ByteRange::offset);
    std::size_t count = 0;
    for (auto r : ranges_) {
        if (count && r.offset <= ranges_[count - 1].offset + ranges_[count - 1].size) {
            auto& last = ranges_[count - 1];
            last.size = std::max(last.offset + last.size, r.offset + r.size) - last.offset;
        } else ranges_[count++] = r;
    }
    ranges_.resize(count);
}
std::uint64_t RangeSet::bytes() const {
    std::uint64_t result = 0;
    for (auto r : ranges_) result += r.size;
    return result;
}
Subscription::Subscription(std::shared_ptr<Detail::Observer> observer)
    : observer_(std::move(observer)) {}
Subscription& Subscription::operator=(Subscription&& other) noexcept {
    if (this != &other) { reset(); observer_ = std::move(other.observer_); }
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
Completion::Completion() : state_(std::make_shared<Detail::CompletionState>()) {
    state_->status = Status::Ready;
}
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
CompletionSource::CompletionSource() : state_(std::make_shared<Detail::CompletionState>()),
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
StorageAPI& Candidate::storage() const { return destination_.storage(); }
Snapshot Candidate::seal(Completion produced) && {
    destination_.storage(); // reject a consumed candidate before creating a snapshot
    std::shared_ptr<const StorageAPI> storage{std::move(destination_.storage_)};
    produced.retain(storage);
    return Snapshot{std::make_shared<Detail::SnapshotState>(stamp_, std::move(storage), std::move(produced))};
}
Changes Changes::since(Stamp base, std::vector<ByteRange> ranges) {
    return {base, std::move(ranges)};
}
Source::Source(DatasetId dataset, std::size_t journalLimit) : dataset_(dataset), journalLimit_(journalLimit) {
    if (dataset == DatasetId{}) throw Error("Zero dataset identity");
}
Snapshot Source::publish(WriteLease write, Changes changes, Completion produced) {
    const auto layout = write.storage().layout();
    RangeSet ranges(layout.bytes, changes.ranges);
    std::lock_guard lock(mutex_);
    Version version{1, 1};
    if (latest_) {
        version = latest_->stamp().version;
        auto& counter = layout == latest_->layout() ? version.revision : version.epoch;
        if (counter == std::numeric_limits<std::uint64_t>::max()) throw Error("Version exhausted");
        ++counter;
        if (layout != latest_->layout()) version.revision = 1;
    }
    if (changes.base) {
        if (!latest_ || *changes.base != latest_->stamp() || layout != latest_->layout())
            throw Error("Dirty ranges require the latest stamp and the same layout");
        latest_->produced().requireReady();
    } else if (!changes.ranges.empty()) throw Error("Dirty ranges require a base stamp");
    const Stamp stamp{dataset_, version};
    std::shared_ptr<const StorageAPI> storage{std::move(write.storage_)};
    // A pending producer may still use the allocation after all snapshots disappear.
    // Retain storage alone: retaining SnapshotState here would form an event cycle.
    produced.retain(storage);
    Snapshot snapshot{std::make_shared<Detail::SnapshotState>(
        stamp, std::move(storage), std::move(produced))};
    journal_.push_back({stamp, changes.base, std::move(ranges)});
    while (journal_.size() > journalLimit_) journal_.pop_front();
    latest_ = snapshot;
    return snapshot;
}
std::optional<Snapshot> Source::latest() const {
    std::lock_guard lock(mutex_);
    return latest_;
}
ChangePlan Source::changesSince(Stamp base, const Snapshot& target) const {
    if (target.stamp().dataset != dataset_) throw Error("Target belongs to another dataset");
    const auto extent = target.layout().bytes;
    const auto full = [&] {
        const ByteRange range{0, extent};
        return ChangePlan{true, RangeSet{extent, std::span{&range, 1}}};
    };
    if (base == target.stamp()) return {false, RangeSet{extent, {}}};
    if (base.dataset != dataset_ || base.version.epoch != target.stamp().version.epoch ||
        base.version > target.stamp().version) return full();
    std::lock_guard lock(mutex_);
    std::vector<ByteRange> ranges;
    auto current = base;
    for (const auto& entry : journal_) {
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
Replica::Replica(DatasetId dataset, DomainId domain) : dataset_(dataset), domain_(domain) {
    if (dataset == DatasetId{} || !domain.value) throw Error("Zero replica identity");
}
Replica::Result Replica::publish(const Snapshot& candidate) {
    if (candidate.stamp().dataset != dataset_ || candidate.domain() != domain_)
        throw Error("Replica dataset or domain mismatch");
    if (candidate.produced().status() == Completion::Status::Pending) return Result::NotReady;
    candidate.produced().requireReady();
    std::lock_guard lock(mutex_);
    if (visible_) {
        if (candidate.stamp() == visible_->stamp()) return Result::Unchanged;
        if (candidate.stamp().version < visible_->stamp().version) return Result::Outdated;
    }
    visible_ = candidate;
    return Result::Published;
}
std::optional<ReadLease> Replica::tryRead() const {
    std::lock_guard lock(mutex_);
    if (!visible_) return std::nullopt;
    return visible_->read();
}
}
