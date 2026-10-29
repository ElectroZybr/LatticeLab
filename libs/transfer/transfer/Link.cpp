#include "Link.hpp"
#include "detail/Observer.hpp"
#include <Lattice/tools/Exception.hpp>
#include <algorithm>
#include <atomic>
#include <deque>

namespace Transfer {
using Error = Lattice::Exception<Link>;
namespace Detail {
struct LinkState;
struct RequestState {
    RequestState(Snapshot target, std::weak_ptr<LinkState> link)
        : stamp(target.stamp()), target(std::move(target)), link(std::move(link)) {}
    const Stamp stamp;
    mutable std::mutex mutex;
    std::optional<Snapshot> target, result;
    Request::Status status{Request::Status::Pending};
    std::exception_ptr error;
    CompletionSource done;
    Subscription produced;
    std::weak_ptr<LinkState> link;

    bool finished() const {
        std::lock_guard lock(mutex);
        return status != Request::Status::Pending;
    }
    std::optional<Snapshot> pinned() const {
        std::lock_guard lock(mutex);
        return status == Request::Status::Pending ? target : std::nullopt;
    }
    bool finish(Request::Status to, std::optional<Snapshot> value, std::exception_ptr failure) {
        std::optional<Snapshot> released;
        {
            std::lock_guard lock(mutex);
            if (status != Request::Status::Pending) return false;
            status = to;
            result = std::move(value);
            error = failure;
            released.swap(target);
        }
        produced.reset();
        if (failure)
            done.fail(failure);
        else
            done.succeed();
        return true;
    }
    bool succeed(Snapshot value) { return finish(Request::Status::Ready, std::move(value), {}); }
    bool fail(std::exception_ptr failure) { return finish(Request::Status::Failed, {}, std::move(failure)); }
    std::optional<Snapshot> ready() const {
        std::lock_guard lock(mutex);
        return result;
    }
};

struct LinkState : std::enable_shared_from_this<LinkState> {
    LinkState(SourceAPI& source, std::unique_ptr<Replica> owned, Replica& replica, TransportAPI& transport,
              ExecutorAPI& executor, LinkOptions options)
        : source(source), owned(std::move(owned)), replica(replica), destination(replica.provider()),
          transport(transport), executor(executor), options(options) {}
    SourceAPI& source;
    std::unique_ptr<Replica> owned;
    Replica& replica;
    StorageProviderAPI& destination;
    TransportAPI& transport;
    ExecutorAPI& executor;
    LinkOptions options;
    std::atomic<bool> closing{}, posted{};
    bool running{}, again{}, alias{}, latestTurn{};
    std::optional<Stamp> attempted;
    std::optional<Snapshot> awaitingProducer;
    std::optional<Operation> operation;
    Subscription sourceSubscription, producerSubscription, poolSubscription, admissionSubscription,
        operationSubscription;
    CompletionSource drained;
    mutable std::mutex viewMutex;
    TransferStats counters;
    std::exception_ptr lastError;
    std::vector<std::weak_ptr<Observer>> followers;
    std::deque<std::shared_ptr<RequestState>> requests;
    std::shared_ptr<RequestState> serving;
    std::optional<Snapshot> moving;                     // the source version of the operation in flight
    std::vector<std::weak_ptr<RequestState>> delivered; // results held by their consumers

    void record(std::exception_ptr error) {
        std::lock_guard lock(viewMutex);
        lastError = std::move(error);
    }
    std::optional<ReadLease> read() const { return replica.tryRead(); }
    void withdraw() { replica.clear(); }
    const Projection* projection() const { return options.projection ? &*options.projection : nullptr; }
    /// The layout a version of `target` has here: its own, or its projection's.
    Layout placedLayout(const Snapshot& target) const {
        return projection() ? projection()->layout(target.layout()) : target.layout();
    }
    // Older versions (from exact requests) never replace a newer visible one. The Replica
    // journal gets the changes since its visible version, for the next Link in a chain: the
    // source's changes of `version`, at their places here.
    bool publish(const Snapshot& placed, const Snapshot& version) {
        auto changes = Changes::full();
        if (auto previous = replica.latest()) {
            const auto from = previous->stamp();
            if (from.version >= placed.stamp().version) return false;
            if (auto plan = source.changesSince(from, version); !plan.full)
                changes = Changes::since(from, projection() ? projection()->placed(plan.ranges.ranges())
                                                            : std::vector<ByteRange>{plan.ranges.ranges().begin(),
                                                                                     plan.ranges.ranges().end()});
        }
        return replica.publish(placed, std::move(changes)) == Replica::Result::Published;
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
    std::optional<Snapshot> shown() const { return replica.latest(); }
    void step() {
        if (closing) {
            sourceSubscription.reset();
            producerSubscription.reset();
            poolSubscription.reset();
            admissionSubscription.reset();
            awaitingProducer.reset();
            std::deque<std::shared_ptr<RequestState>> abandoned;
            {
                std::lock_guard lock(viewMutex);
                abandoned.swap(requests);
            }
            for (const auto& request : abandoned) request->fail(std::make_exception_ptr(Error("Link closed")));
            if (operation && operation->completion().status() == Completion::Status::Pending) {
                operation->requestCancel();
                return;
            }
            operationSubscription.reset();
            operation.reset();
            serving.reset();
            moving.reset();
            if (owned) owned->close();
            drained.succeed();
            return;
        }
        if (operation) {
            if (operation->completion().status() == Completion::Status::Pending) {
                nextRequest(); // versions already here do not wait for the transfer in flight
                emit();
                return;
            }
            operationSubscription.reset();
            auto request = std::exchange(serving, nullptr);
            try {
                auto result = operation->result();
                const auto stats = operation->stats();
                {
                    std::lock_guard lock(viewMutex);
                    counters.logicalBytes += stats.logicalBytes;
                    counters.copiedBytes += stats.copiedBytes;
                    counters.preparedBytes += stats.preparedBytes;
                }
                if (request) share(result);
                if (publish(result, *moving)) alias = false;
            } catch (...) {
                if (request)
                    request->fail(std::current_exception());
                else
                    record(std::current_exception());
            }
            operation.reset();
            moving.reset(); // a failed operation leaves it: the source buffer must not stay pinned
            if (request) forget(request);
        }
        auto target = source.latest();
        bool latestDue = false;
        if (!target) {
            producerSubscription.reset();
            awaitingProducer.reset();
            if (alias && source.bufferCapacity() == 1) withdraw();
        } else if (attempted != target->stamp()) {
            if (auto current = shown(); current && current->stamp() == target->stamp()) {
                attempted = target->stamp(); // an exact request already placed it
            } else {
                switch (target->produced().status()) {
                case Completion::Status::Pending:
                    if (!awaitingProducer || awaitingProducer->stamp() != target->stamp()) {
                        producerSubscription.reset();
                        awaitingProducer = *target;
                        producerSubscription = target->produced().subscribe([weak = weak_from_this()] {
                            if (auto self = weak.lock(); self && !self->closing) self->wake();
                        });
                    }
                    break;
                case Completion::Status::Failed:
                    producerSubscription.reset();
                    awaitingProducer.reset();
                    attempted = target->stamp();
                    try {
                        target->produced().requireReady();
                    } catch (...) { record(std::current_exception()); }
                    break;
                case Completion::Status::Ready:
                    producerSubscription.reset();
                    awaitingProducer.reset();
                    latestDue = true;
                    break;
                }
            }
        }
        auto exact = nextRequest();
        if (exact && !(latestDue && latestTurn))
            serveRequest(*exact);
        else if (latestDue)
            serveLatest(*target);
        emit();
    }
    // The first queued request whose producer is ready; requests already placed or
    // whose producer failed are finished here without a transfer.
    std::optional<std::pair<std::shared_ptr<RequestState>, Snapshot>> nextRequest() {
        std::vector<std::shared_ptr<RequestState>> queued;
        {
            std::lock_guard lock(viewMutex);
            std::erase_if(requests, [](const auto& request) { return request->finished(); });
            queued.assign(requests.begin(), requests.end());
        }
        const auto found = present();
        std::optional<std::pair<std::shared_ptr<RequestState>, Snapshot>> next;
        for (const auto& request : queued) {
            if (serving && request->stamp == serving->stamp) continue; // shares the work in flight
            auto target = request->pinned();
            if (!target) continue;
            if (auto same = std::ranges::find(found, target->stamp(), &Snapshot::stamp); same != found.end()) {
                if (request->succeed(*same)) delivered.push_back(request);
                continue;
            }
            const auto status = target->produced().status();
            if (status == Completion::Status::Failed) {
                try {
                    target->produced().requireReady();
                } catch (...) { request->fail(std::current_exception()); }
            } else if (status == Completion::Status::Ready && !next) {
                next.emplace(request, std::move(*target));
            }
        }
        std::lock_guard lock(viewMutex);
        std::erase_if(requests, [](const auto& request) { return request->finished(); });
        return next;
    }
    // Every pending request for this version gets the same result: one transfer for all,
    // even if the request that started it was cancelled.
    void share(const Snapshot& result) {
        std::vector<std::shared_ptr<RequestState>> queued;
        {
            std::lock_guard lock(viewMutex);
            queued.assign(requests.begin(), requests.end());
        }
        for (const auto& request : queued)
            if (request->stamp == result.stamp() && request->succeed(result)) delivered.push_back(request);
    }
    // Versions already present in the destination: visible latest and results still held.
    std::vector<Snapshot> present() {
        std::erase_if(delivered, [](const auto& weak) { return weak.expired(); });
        std::vector<Snapshot> found;
        if (auto current = shown()) found.push_back(std::move(*current));
        for (const auto& weak : delivered)
            if (auto request = weak.lock())
                if (auto result = request->ready()) found.push_back(std::move(*result));
        return found;
    }
    // The newest present version of the same epoch not after target: the cheapest delta base.
    std::optional<Snapshot> baseFor(const Snapshot& target) {
        std::optional<Snapshot> base;
        for (auto& candidate : present()) {
            const auto version = candidate.stamp().version;
            if (candidate.stamp().dataset != target.stamp().dataset || version.epoch != target.stamp().version.epoch ||
                version > target.stamp().version || candidate.layout() != placedLayout(target))
                continue;
            if (!base || base->stamp().version < version) base = std::move(candidate);
        }
        return base;
    }
    void forget(const std::shared_ptr<RequestState>& request) {
        std::lock_guard lock(viewMutex);
        std::erase(requests, request);
    }
    void serveLatest(const Snapshot& target) {
        try {
            switch (begin(target)) {
            case Outcome::Waiting: return;
            case Outcome::Placed:
                if (publish(target, target)) alias = true;
                break;
            case Outcome::Started: break;
            }
        } catch (...) {
            attempted = target.stamp();
            latestTurn = false;
            throw;
        }
        attempted = target.stamp();
        latestTurn = false;
    }
    void serveRequest(std::pair<std::shared_ptr<RequestState>, Snapshot>& next) {
        auto& [request, target] = next;
        try {
            switch (begin(target)) {
            case Outcome::Waiting: return;
            case Outcome::Placed:
                share(target);
                if (publish(target, target)) alias = true;
                forget(request);
                again = true;
                break;
            case Outcome::Started: serving = request; break;
            }
        } catch (...) {
            request->fail(std::current_exception());
            forget(request);
            again = true;
        }
        latestTurn = true;
    }
    enum class Outcome { Waiting, Started, Placed };
    // Starts moving a producer-ready target into the destination. Waiting: a subscription
    // wakes the Link later. Placed: the target itself is usable here (alias). Throws when
    // this target cannot be moved.
    Outcome begin(const Snapshot& target) {
        const auto support = transport.inspect({target, destination, nullptr, projection()});
        if (options.preferAlias && support.alias && !projection() && target.domain() == destination.domain() &&
            destination.acceptsAlias(target.storage()))
            return Outcome::Placed;
        if (!support.full && !support.delta)
            throw Error("Transport rejected this transfer: {}",
                        support.rejection.empty() ? "no reason given" : support.rejection);
        if (awaitAdmission()) return Outcome::Waiting;
        admissionSubscription.reset();
        const auto layout = placedLayout(target);
        auto write = replica.tryAcquire(layout);
        if (!write && replica.bufferCapacity() == 1) {
            withdraw(); // single-buffer mode explicitly withdraws idle cached visibility
            write = replica.tryAcquire(layout);
        }
        if (!write) {
            poolSubscription = replica.available().subscribe([weak = weak_from_this()] {
                if (auto self = weak.lock(); self && !self->closing) self->wake();
            });
            return Outcome::Waiting;
        }
        poolSubscription.reset();
        // Ranges stay in source coordinates; with a projection, only those inside its parts.
        const auto extent = target.layout().bytes;
        const ByteRange whole{0, extent};
        const auto everything =
            projection() ? RangeSet{extent, projection()->parts()} : RangeSet{extent, std::span{&whole, 1}};
        ChangePlan plan{true, everything};
        const auto base = support.delta ? baseFor(target) : std::nullopt;
        if (base) plan = source.changesSince(base->stamp(), target);
        if (plan.full)
            plan.ranges = everything;
        else if (projection())
            plan.ranges = RangeSet{extent, projection()->select(plan.ranges.ranges())};
        auto valid = [&](const RangeSet& ranges) {
            if (!support.offsetAlignment || !support.sizeGranularity || ranges.ranges().size() > support.maxRanges ||
                ranges.bytes() > support.maxBytes)
                return false;
            for (auto range : ranges.ranges())
                if (range.offset % support.offsetAlignment || range.size % support.sizeGranularity) return false;
            return true;
        };
        if (!valid(plan.ranges)) plan = {true, everything};
        if ((plan.full && !support.full) || !valid(plan.ranges))
            throw Error("Transport cannot execute this full/delta plan: {}",
                        support.rejection.empty() ? "no reason given" : support.rejection);
        try {
            operation = transport.start({target,
                                         projection() ? Candidate{target, *projection(), std::move(*write)}
                                                      : Candidate{target, std::move(*write)},
                                         plan.full ? TransferMode::Full : TransferMode::Delta, std::move(plan.ranges),
                                         plan.full ? std::nullopt : base, options.projection});
        } catch (...) {
            if (awaitAdmission()) return Outcome::Waiting;
            throw;
        }
        moving = target;
        // Strong ownership only while physical work is in flight. The one-shot
        // callback breaks the cycle at completion, including after Link destruction.
        operationSubscription = operation->completion().subscribe([self = shared_from_this()] { self->wake(); });
        return Outcome::Started;
    }
};

}

Request::Request(std::shared_ptr<Detail::RequestState> state) : state_(std::move(state)) {}
Stamp Request::target() const { return state_->stamp; }
Request::Status Request::status() const {
    std::lock_guard lock(state_->mutex);
    return state_->status;
}
Completion Request::completion() const { return state_->done.completion(); }
ReadLease Request::read() const {
    std::lock_guard lock(state_->mutex);
    if (state_->result) return state_->result->read();
    if (state_->error) std::rethrow_exception(state_->error);
    throw Error("Exact request is not ready");
}
void Request::cancel() {
    if (!state_->finish(Status::Cancelled, {}, std::make_exception_ptr(Error("Exact request cancelled")))) return;
    if (auto link = state_->link.lock(); link && !link->closing) link->wake();
}

Link::Link(SourceAPI& source, StorageProviderAPI& destination, TransportAPI& transport, ExecutorAPI& executor,
           LinkOptions options) {
    if (!options.destination.buffers) throw Error("Link requires a nonzero destination buffer limit");
    auto owned = std::make_unique<Replica>(source.dataset(), destination, options.destination);
    auto& replica = *owned;
    state_ = std::make_shared<Detail::LinkState>(source, std::move(owned), replica, transport, executor, options);
    start();
}
Link::Link(SourceAPI& source, Replica& destination, TransportAPI& transport, ExecutorAPI& executor, LinkOptions options)
    : state_(std::make_shared<Detail::LinkState>(source, nullptr, destination, transport, executor, options)) {
    if (destination.dataset() != source.dataset()) throw Error("Replica of another dataset");
    start();
}
void Link::start() {
    auto& source = state_->source;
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
Request Link::request(Snapshot target) {
    if (state_->closing) throw Error("Closed Link");
    if (target.stamp().dataset != state_->source.dataset()) throw Error("Exact request for another dataset");
    auto request = std::make_shared<Detail::RequestState>(target, state_);
    if (target.produced().status() == Completion::Status::Pending)
        request->produced = target.produced().subscribe([weak = std::weak_ptr{state_}] {
            if (auto self = weak.lock(); self && !self->closing) self->wake();
        });
    {
        std::lock_guard lock(state_->viewMutex);
        std::erase_if(state_->requests, [](const auto& queued) { return queued->finished(); });
        if (state_->requests.size() >= state_->options.requests) {
            request->fail(std::make_exception_ptr(
                Error("Backpressure: {} exact requests already queued", state_->options.requests)));
            return Request{std::move(request)};
        }
        state_->requests.push_back(request);
    }
    state_->wake();
    return Request{std::move(request)};
}
std::optional<ReadLease> Link::tryRead() const { return state_->read(); }
TransferStats Link::stats() const {
    std::lock_guard lock(state_->viewMutex);
    return state_->counters;
}
PoolStats Link::poolStats() const { return state_->replica.poolStats(); }
Replica& Link::replica() const { return state_->replica; }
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
