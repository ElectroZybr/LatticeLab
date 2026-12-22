#pragma once

#include <limits>
#include <vector>
#include <tasks/Pool.hpp>
#include <transfer/Source.hpp>
#include <transfer/Versions.hpp>
#include <parallel/Access.hpp>

namespace Parallel::Cpu {

enum class Status { WaitingInputs, Backpressure, Published };
struct Result {
    Status status;
    std::optional<Transfer::Snapshot> snapshot;
};

/// Explicit CPU executor for a full private result, not an automatic scheduler.
/// Bind maps/validates all native views once and returns kernel(begin,end), split over the
/// workers by rows, or a kernel with run(pool, workers) that distributes the work itself
/// (a scan, a reduction). A kernel may provide validate() for domain-specific checks before publication. It must fully
/// initialize the output, including unused capacity/header/padding where applicable.
/// Source and this call belong to its owner context. Pool joins before returning or
/// rethrowing; leases and the private write therefore outlive every worker on failure too.
template<class Bind>
Result execute(Tasks::Pool& pool, size_t workers, Transfer::Source& output, const Access& writeAccess,
               std::span<const Dependency> inputs, Bind&& bind) {
    using Error = Lattice::Exception<Result>;
    const auto region = writeAccess.region();
    if (writeAccess.resource() != output.dataset() || writeAccess.mode() != AccessMode::Write || !region.isWhole())
        throw Error("CPU execution requires a whole-resource Write for its output Source");
    if (region.size() > std::numeric_limits<size_t>::max() - 63)
        throw Error("work extent exceeds the CPU partition address space");
    if (output.isClosed()) throw Error("output Source is closed");
    bool waiting = false;
    for (const auto& input : inputs) {
        const auto completion = input.produced();
        if (completion.status() == Async::Completion::Status::Failed) completion.requireReady();
        waiting |= completion.status() == Async::Completion::Status::Pending;
    }
    if (waiting) return {Status::WaitingInputs, {}};
    std::vector<Transfer::ReadLease> reads;
    reads.reserve(inputs.size());
    for (const auto& input : inputs) reads.push_back(std::move(*input.acquire()));
    auto write = output.write();
    if (!write) return {Status::Backpressure, {}};
    if (write->lease().storage().layout().schema != writeAccess.schema()) throw Error("output schema mismatch");
    auto kernel = bind(std::span<const Transfer::ReadLease>{reads}, write->lease());
    if constexpr (requires { kernel.run(pool, workers); })
        kernel.run(pool, workers);
    else
        pool.forPartitions(size_t(region.size()), workers, kernel);
    if constexpr (requires { kernel.validate(); }) kernel.validate();
    auto snapshot = write->publish();
    return {Status::Published, std::move(snapshot)};
}

template<class Bind>
Result execute(Tasks::Pool& pool, size_t workers, Transfer::Versions& output, Transfer::DomainAPI& domain,
               const Access& writeAccess, std::span<const Dependency> inputs, Bind&& bind) {
    using Error = Lattice::Exception<Result>;
    const auto region = writeAccess.region();
    if (writeAccess.resource() != output.source().dataset() || writeAccess.mode() != AccessMode::Write ||
        !region.isWhole())
        throw Error("CPU execution requires a whole-resource Write for its output Versions");
    if (region.size() > std::numeric_limits<size_t>::max() - 63)
        throw Error("work extent exceeds the CPU partition address space");
    if (output.source().isClosed()) throw Error("output Versions is closed");
    bool waiting = false;
    for (const auto& input : inputs) {
        const auto completion = input.produced();
        if (completion.status() == Async::Completion::Status::Failed) completion.requireReady();
        waiting |= completion.status() == Async::Completion::Status::Pending;
    }
    if (waiting) return {Status::WaitingInputs, {}};
    std::vector<Transfer::ReadLease> reads;
    reads.reserve(inputs.size());
    for (const auto& input : inputs) reads.push_back(std::move(*input.acquire()));
    auto write = output.write(domain);
    if (!write) return {Status::Backpressure, {}};
    if (write->storage().layout().schema != writeAccess.schema()) throw Error("output schema mismatch");
    auto kernel = bind(std::span<const Transfer::ReadLease>{reads}, *write);
    if constexpr (requires { kernel.run(pool, workers); })
        kernel.run(pool, workers);
    else
        pool.forPartitions(size_t(region.size()), workers, kernel);
    if constexpr (requires { kernel.validate(); }) kernel.validate();
    auto snapshot = output.publish(std::move(*write));
    return {Status::Published, std::move(snapshot)};
}
}
