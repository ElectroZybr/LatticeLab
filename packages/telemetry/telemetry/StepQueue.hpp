#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include <Lattice/kernel/PipelineAPI.hpp>
#include <lattice-tools/Exception.hpp>

#include "TimeSeries.hpp"

namespace Telemetry {

/// Wait-free single-producer single-consumer bounded ring buffer for cross-thread step sampling.
/// Producer (simulation/worker thread) pushes samples without locking or blocking the host thread;
/// consumer (host thread in maintain) drains them into TimeSeries.
class StepQueue {
public:
    explicit StepQueue(size_t capacity = 4096) : capacity_(nextPowerOfTwo(capacity)), buffer_(capacity_) {}

    /// Producer thread only. Returns false and increments dropped counter when full.
    bool push(double x, double y) noexcept {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t next = (tail + 1) & (capacity_ - 1);
        if (next == head_.load(std::memory_order_acquire)) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        buffer_[tail] = {x, y};
        tail_.store(next, std::memory_order_release);
        return true;
    }

    /// Consumer thread only. Drains all currently queued samples in FIFO order.
    template<class Fn>
    size_t drain(Fn&& consume) {
        size_t head = head_.load(std::memory_order_relaxed);
        const size_t tail = tail_.load(std::memory_order_acquire);
        size_t count = 0;
        while (head != tail) {
            consume(buffer_[head]);
            head = (head + 1) & (capacity_ - 1);
            ++count;
        }
        if (count > 0) head_.store(head, std::memory_order_release);
        return count;
    }

    uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }
    void setDropped(uint64_t value) noexcept { dropped_.store(value, std::memory_order_relaxed); }
    void resetDropped() noexcept { dropped_.store(0, std::memory_order_relaxed); }
    size_t capacity() const noexcept { return capacity_ - 1; }

private:
    static size_t nextPowerOfTwo(size_t requested) {
        if (requested == 0) throw Lattice::Exception<StepQueue>("StepQueue capacity must be positive");
        size_t n = 2;
        while (n <= requested) n <<= 1;
        return n;
    }

    size_t capacity_ = 0;
    std::vector<Sample> buffer_;
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
    std::atomic<uint64_t> dropped_{0};
};

/// Pipeline stage that samples values directly on the pipeline's worker thread into a StepQueue.
/// The observed simulation/object knows nothing about Telemetry; composition places this stage in a Pipeline.
class StepSampler final : public Lattice::PipelineAPI {
public:
    using Reader = std::function<double()>;

    StepSampler(StepQueue& queue, Reader readY, Reader readX = {})
        : queue_(queue), readY_(std::move(readY)), readX_(std::move(readX)) {
        if (!readY_) throw Lattice::Exception<StepSampler>("StepSampler requires a Y reader");
    }

    void run() override {
        const double x = readX_ ? readX_() : static_cast<double>(step_++);
        const double y = readY_();
        queue_.push(x, y);
    }

private:
    StepQueue& queue_;
    Reader readY_;
    Reader readX_;
    uint64_t step_ = 0;
};

} // namespace Telemetry
