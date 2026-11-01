#include "Operation.hpp"

#include <lattice-tools/Exception.hpp>
#include <mutex>
#include <utility>

namespace Transfer {
using Error = Lattice::Exception<Operation>;
TransferJob::TransferJob(Snapshot source, Candidate destination, TransferMode mode, RangeSet ranges,
                         std::optional<Snapshot> base, std::optional<Projection> projection,
                         Async::ProgressInterest interest)
    : source_(std::move(source)), destination_(std::move(destination)), mode_(mode),
      ranges_(source_.layout().bytes, ranges.ranges()), base_(std::move(base)), projection_(std::move(projection)),
      interest_(std::move(interest)) {
    const auto layout = projection_ ? projection_->layout(source_.layout()) : source_.layout();
    if (destination_.stamp() != source_.stamp() || destination_.storage().layout() != layout)
        throw Error("Transfer destination must preserve the source stamp and its (projected) layout");
    for (const auto range : ranges_.ranges()) place(range); // each range inside one part
    if (mode_ == TransferMode::Full) {
        if (base_ || ranges_.bytes() != layout.bytes)
            throw Error("Full transfer requires complete coverage and no delta base");
    } else if (mode_ == TransferMode::Delta) {
        if (!base_ || base_->stamp().dataset != source_.stamp().dataset ||
            base_->stamp().version.epoch != source_.stamp().version.epoch ||
            base_->stamp().version >= source_.stamp().version || base_->layout() != layout)
            throw Error("Delta requires an older compatible base from the same dataset epoch");
        if (base_->domain() != destination_.storage().domain())
            throw Error("Delta base must already be available in the destination domain");
    } else
        throw Error("Unknown transfer mode");
}
namespace Detail {
struct OperationState {
    explicit OperationState(TransferJob job) : total(job.ranges().bytes()), job(std::move(job)) {}
    const std::uint64_t total;
    std::atomic<std::uint64_t> advanced{};
    std::mutex mutex;
    std::optional<TransferJob> job;
    std::optional<Snapshot> result;
    CompletionSource done;
    TransferStats stats;
    std::atomic<bool> cancel{};
    bool settled{};
};
}
Operation::Operation(std::shared_ptr<Detail::OperationState> state) : state_(std::move(state)) {}
Completion Operation::completion() const { return state_->done.completion(); }
Snapshot Operation::result() const {
    completion().requireReady();
    std::lock_guard lock(state_->mutex);
    return *state_->result;
}
TransferStats Operation::stats() const {
    std::lock_guard lock(state_->mutex);
    return state_->stats;
}
Async::Progress Operation::progress() const {
    const auto status = completion().status();
    const auto done =
        status == Completion::Status::Ready ? state_->total : state_->advanced.load(std::memory_order_relaxed);
    return {.phase = status == Completion::Status::Pending ? "transfer"
                     : status == Completion::Status::Ready ? "done"
                                                           : "failed",
            .done = done,
            .total = state_->total,
            .unit = "bytes"};
}
void Operation::requestCancel() const { state_->cancel.store(true); }
Async::Job Operation::job() const {
    struct Progress final : Async::ProgressAPI {
        explicit Progress(Operation operation) : operation(std::move(operation)) {}
        Async::Progress progress() const override { return operation.progress(); }
        Operation operation;
    };
    return {completion(), std::make_shared<const Progress>(*this), [operation = *this] { operation.requestCancel(); }};
}
OperationSource::OperationSource(TransferJob job)
    : state_(std::make_shared<Detail::OperationState>(std::move(job))),
      abandoned_(std::make_exception_ptr(Error("Backend abandoned transfer operation"))) {}
OperationSource::~OperationSource() { finish(abandoned_, {}); }
Operation OperationSource::operation() const { return Operation{state_}; }
TransferJob& OperationSource::job() {
    std::lock_guard lock(state_->mutex);
    if (state_->settled) throw Error("Transfer operation is already settled");
    return *state_->job;
}
bool OperationSource::cancelRequested() const { return state_->cancel.load(); }
void OperationSource::advance(std::uint64_t bytes) { state_->advanced.fetch_add(bytes, std::memory_order_relaxed); }
bool OperationSource::succeed(TransferStats stats) { return finish({}, stats); }
bool OperationSource::fail(std::exception_ptr error, TransferStats stats) {
    if (!error) throw Error("Failure requires an exception");
    return finish(std::move(error), stats);
}
bool OperationSource::finish(std::exception_ptr error, TransferStats stats) {
    const auto state = state_; // completion callbacks can destroy the backend owner
    std::optional<TransferJob> released;
    {
        std::lock_guard lock(state->mutex);
        if (state->settled) return false;
        if (!error) {
            try {
                state->job->source().produced().requireReady();
                if (state->job->base()) state->job->base()->produced().requireReady();
                state->result = std::move(state->job->destination()).seal();
            } catch (...) { error = std::current_exception(); }
        }
        state->settled = true;
        state->stats = stats;
        released.swap(state->job);
    }
    released.reset(); // source/base pins and failed candidates outside the lock
    if (error)
        state->done.fail(std::move(error));
    else
        state->done.succeed();
    return true;
}
}
