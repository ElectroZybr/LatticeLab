#include "Link.hpp"
#include "detail/Observer.hpp"
#include <Lattice/tools/Exception.hpp>
#include <atomic>

namespace Transfer {
using Error = Lattice::Exception<Link>;
namespace Detail {
struct LinkState : std::enable_shared_from_this<LinkState> {
    LinkState(Source& source, StorageProviderAPI& destination, TransportAPI& transport, ExecutorAPI& executor,
              LinkOptions options)
        : source(source), destination(destination), transport(transport), executor(executor), options(options) {}
    Source& source;
    StorageProviderAPI& destination;
    TransportAPI& transport;
    ExecutorAPI& executor;
    LinkOptions options;
    std::atomic<bool> closing{}, posted{};
    bool running{}, again{}, alias{};
    std::optional<Stamp> attempted;
    std::optional<Snapshot> placed, awaitingProducer;
    std::optional<Operation> operation;
    Subscription sourceSubscription, producerSubscription, poolSubscription, admissionSubscription,
        operationSubscription;
    std::shared_ptr<BufferPool> pool;
    CompletionSource drained;
    mutable std::mutex viewMutex;
    std::optional<Snapshot> visible;
    TransferStats counters;
    std::exception_ptr lastError;
    std::vector<std::weak_ptr<Observer>> followers;

    void record(std::exception_ptr error) {
        std::lock_guard lock(viewMutex);
        lastError = std::move(error);
    }
    std::optional<ReadLease> read() const {
        std::lock_guard lock(viewMutex);
        if (!visible) return {};
        return visible->read();
    }
    void withdraw() {
        std::optional<Snapshot> retired;
        {
            std::lock_guard lock(viewMutex);
            retired.swap(visible);
        }
        placed.reset();
    }
    void publish(Snapshot snapshot) {
        std::optional<Snapshot> retired;
        {
            std::lock_guard lock(viewMutex);
            if (visible && visible->stamp().version >= snapshot.stamp().version) return;
            retired.swap(visible);
            visible = snapshot;
        }
        placed = std::move(snapshot);
    }
    void wake() {
        if (posted.exchange(true)) return;
        auto self = shared_from_this();
        try {
            if (executor.post([self] {
                    self->posted = false;
                    self->run();
                }))
                return;
        } catch (...) { record(std::current_exception()); }
        posted = false;
        closing = true;
        auto error = std::make_exception_ptr(Error("Link executor rejected delivery; keep executor alive until drain"));
        record(error);
        // A refused owner task cannot safely run cleanup on this arbitrary thread.
        // Drain stays pending; restore delivery and call close again to finish it.
        // In-flight native resources remain retained by the completion callback.
    }
    // A busy transport frees capacity later; the version stays unattempted until then.
    bool awaitAdmission() {
        auto admission = transport.admission();
        if (admission.status() != Completion::Status::Pending) return false;
        admissionSubscription = admission.subscribe([weak = weak_from_this()] {
            if (auto self = weak.lock(); self && !self->closing) self->wake();
        });
        emit();
        return true;
    }
    void emit() {
        std::vector<std::weak_ptr<Observer>> watchers;
        {
            std::lock_guard lock(viewMutex);
            watchers = followers;
        }
        for (const auto& weak : watchers) {
            if (closing) break;
            if (auto observer = weak.lock())
                if (auto error = invoke(observer)) record(error);
        }
    }
    void run() {
        if (running) {
            again = true;
            return;
        }
        running = true;
        do {
            again = false;
            try {
                step();
            } catch (...) { record(std::current_exception()); }
        } while (again);
        running = false;
    }
    void step() {
        if (closing) {
            sourceSubscription.reset();
            producerSubscription.reset();
            poolSubscription.reset();
            admissionSubscription.reset();
            awaitingProducer.reset();
            if (operation && operation->completion().status() == Completion::Status::Pending) {
                operation->requestCancel();
                return;
            }
            operationSubscription.reset();
            operation.reset();
            withdraw();
            if (pool) pool->close();
            drained.succeed();
            return;
        }
        if (operation) {
            if (operation->completion().status() == Completion::Status::Pending) {
                emit();
                return;
            }
            operationSubscription.reset();
            try {
                auto result = operation->result();
                const auto stats = operation->stats();
                {
                    std::lock_guard lock(viewMutex);
                    counters.logicalBytes += stats.logicalBytes;
                    counters.copiedBytes += stats.copiedBytes;
                    counters.preparedBytes += stats.preparedBytes;
                }
                publish(std::move(result));
            } catch (...) { record(std::current_exception()); }
            operation.reset();
        }
        auto target = source.latest();
        if (!target) {
            producerSubscription.reset();
            awaitingProducer.reset();
            if (alias && source.bufferCapacity() == 1) withdraw();
            return;
        }
        if (attempted == target->stamp()) {
            emit();
            return;
        }
        const auto producerStatus = target->produced().status();
        if (producerStatus == Completion::Status::Pending) {
            if (!awaitingProducer || awaitingProducer->stamp() != target->stamp()) {
                producerSubscription.reset();
                awaitingProducer = *target;
                producerSubscription = target->produced().subscribe([weak = weak_from_this()] {
                    if (auto self = weak.lock(); self && !self->closing) self->wake();
                });
            }
            emit();
            return;
        }
        producerSubscription.reset();
        awaitingProducer.reset();
        if (producerStatus == Completion::Status::Failed) {
            attempted = target->stamp();
            try {
                target->produced().requireReady();
            } catch (...) { record(std::current_exception()); }
            emit();
            return;
        }
        const auto support = transport.inspect({*target, destination});
        if (options.preferAlias && support.alias && target->domain() == destination.domain() &&
            destination.acceptsAlias(target->storage())) {
            alias = true;
            attempted = target->stamp();
            publish(*target);
            emit();
            return;
        }
        alias = false;
        if (!support.full && !support.delta) {
            attempted = target->stamp();
            throw Error("Transport rejected this transfer: {}",
                        support.rejection.empty() ? "no reason given" : support.rejection);
        }
        if (awaitAdmission()) return;
        admissionSubscription.reset();
        // A new layout gets a new pool. The old one closes: its allocations still held by
        // readers are freed when they let go, not reused. Limits apply per layout.
        if (!pool || pool->layout() != target->layout()) {
            poolSubscription.reset();
            if (pool) pool->close();
            auto created = std::make_shared<BufferPool>(destination, target->layout(), options.destination);
            std::lock_guard lock(viewMutex);
            pool = std::move(created);
        }
        auto write = pool->tryAcquire();
        if (!write && pool->capacity() == 1) {
            withdraw(); // single-buffer mode explicitly withdraws idle cached visibility
            write = pool->tryAcquire();
        }
        if (!write) {
            poolSubscription = pool->available().subscribe([weak = weak_from_this()] {
                if (auto self = weak.lock(); self && !self->closing) self->wake();
            });
            emit();
            return;
        }
        poolSubscription.reset();
        const ByteRange full{0, target->layout().bytes};
        ChangePlan plan{true, RangeSet{target->layout().bytes, std::span{&full, 1}}};
        if (placed && support.delta) plan = source.changesSince(placed->stamp(), *target);
        auto valid = [&](const RangeSet& ranges) {
            if (!support.offsetAlignment || !support.sizeGranularity || ranges.ranges().size() > support.maxRanges ||
                ranges.bytes() > support.maxBytes)
                return false;
            for (auto range : ranges.ranges())
                if (range.offset % support.offsetAlignment || range.size % support.sizeGranularity) return false;
            return true;
        };
        if (!valid(plan.ranges)) plan = {true, RangeSet{target->layout().bytes, std::span{&full, 1}}};
        if ((plan.full && !support.full) || !valid(plan.ranges)) {
            attempted = target->stamp();
            throw Error("Transport cannot execute this full/delta plan: {}",
                        support.rejection.empty() ? "no reason given" : support.rejection);
        }
        try {
            operation = transport.start({*target, Candidate{*target, std::move(*write)},
                                         plan.full ? TransferMode::Full : TransferMode::Delta, std::move(plan.ranges),
                                         plan.full ? std::nullopt : placed});
        } catch (...) {
            if (awaitAdmission()) return;
            attempted = target->stamp();
            throw;
        }
        attempted = target->stamp();
        // Strong ownership only while physical work is in flight. The one-shot
        // callback breaks the cycle at completion, including after Link destruction.
        operationSubscription = operation->completion().subscribe([self = shared_from_this()] { self->wake(); });
        emit();
    }
};
}

Link::Link(Source& source, StorageProviderAPI& destination, TransportAPI& transport, ExecutorAPI& executor,
           LinkOptions options)
    : state_(std::make_shared<Detail::LinkState>(source, destination, transport, executor, options)) {
    if (!options.destination.buffers) throw Error("Link requires a nonzero destination buffer limit");
    state_->sourceSubscription = source.subscribe([weak = std::weak_ptr{state_}, &source] {
        if (auto self = weak.lock()) {
            if (self->closing) return;
            if (source.isClosed()) self->closing = true;
            self->wake();
        }
    });
    state_->wake();
}
Link::~Link() { close(); }
Subscription Link::followLatest(std::function<void(ReadLease)> callback) {
    if (!callback || state_->closing) throw Error("Empty callback or closed Link");
    auto observer = std::make_shared<Detail::Observer>();
    observer->callback = [weak = std::weak_ptr{state_}, callback = std::move(callback),
                          seen = std::make_shared<std::optional<Stamp>>()] {
        auto state = weak.lock();
        if (!state || state->closing) return;
        auto read = state->read();
        if (!read || *seen == read->stamp()) return;
        *seen = read->stamp();
        callback(std::move(*read));
    };
    {
        std::lock_guard lock(state_->viewMutex);
        std::erase_if(state_->followers, [](const auto& p) { return p.expired(); });
        state_->followers.push_back(observer);
    }
    state_->wake();
    return Subscription{std::move(observer)};
}
std::optional<ReadLease> Link::tryRead() const { return state_->read(); }
TransferStats Link::stats() const {
    std::lock_guard lock(state_->viewMutex);
    return state_->counters;
}
PoolStats Link::poolStats() const {
    std::shared_ptr<BufferPool> pool;
    {
        std::lock_guard lock(state_->viewMutex);
        pool = state_->pool;
    }
    return pool ? pool->stats() : PoolStats{};
}
std::exception_ptr Link::error() const {
    std::lock_guard lock(state_->viewMutex);
    return state_->lastError;
}
void Link::close() {
    state_->closing = true;
    state_->wake();
}
Completion Link::drain() const { return state_->drained.completion(); }
}
