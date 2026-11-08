#pragma once

#include <async/Job.hpp>
#include "TransferJob.hpp"
#include <atomic>

namespace Transfer {
struct TransferStats {
    std::uint64_t logicalBytes{}, copiedBytes{}, preparedBytes{};
    // Host time copying between its memory and a backend's staging; 0 when none or not told.
    std::uint64_t hostCopyNanoseconds{};
};
namespace Detail {
struct OperationState;
}

// Dropping the consumer's Operation does not cancel backend work or release its pins.
class Operation {
public:
    Completion completion() const;
    Snapshot result() const; // exact target, even if Replica has since advanced
    TransferStats stats() const;
    /// Bytes of the job's ranges copied so far; moves in steps only while the job's interest is watched.
    Async::Progress progress() const;
    void requestCancel() const;
    /// The same transfer as a job: completion, progress and cancel for whoever watches work.
    Async::Job job() const;

private:
    explicit Operation(std::shared_ptr<Detail::OperationState> state);
    std::shared_ptr<Detail::OperationState> state_;
    friend class OperationSource;
};

// The backend captures/owns this object until native work actually stops. It owns
// the job independently of public Operation objects. Cancelling delivery is separate.
class OperationSource {
public:
    explicit OperationSource(TransferJob job);
    OperationSource(const OperationSource&) = delete;
    OperationSource& operator=(const OperationSource&) = delete;
    ~OperationSource();
    Operation operation() const;
    TransferJob& job(); // backend owner only; invalid after succeed/fail
    bool cancelRequested() const;
    void advance(std::uint64_t bytes); // any thread
    bool succeed(TransferStats stats = {});
    bool fail(std::exception_ptr error, TransferStats stats = {});

private:
    bool finish(std::exception_ptr error, TransferStats stats);
    std::shared_ptr<Detail::OperationState> state_;
    std::exception_ptr abandoned_;
};
}
