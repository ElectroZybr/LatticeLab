#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>

namespace Async {

/// How far work has gone, built on request from the state the work already keeps.
struct Progress {
    std::string_view phase;
    uint64_t done = 0;
    uint64_t total = 0; // 0 — unknown
    std::string_view unit;
};

/// Holds interest in progress; the work may outlive it and the other way round.
class ProgressWatch {
public:
    ProgressWatch() = default;
    ProgressWatch(ProgressWatch&&) noexcept = default;
    ProgressWatch& operator=(ProgressWatch&& other) noexcept {
        if (this != &other) {
            reset();
            watchers_ = std::move(other.watchers_);
        }
        return *this;
    }
    ~ProgressWatch() { reset(); }
    void reset() {
        if (auto watchers = std::move(watchers_)) watchers->fetch_sub(1, std::memory_order_relaxed);
    }

private:
    explicit ProgressWatch(std::shared_ptr<std::atomic<uint32_t>> watchers) : watchers_(std::move(watchers)) {}
    std::shared_ptr<std::atomic<uint32_t>> watchers_;
    friend class ProgressInterest;
};

/// Whether anyone watches some work. While a watch lives the executor may split the work so
/// that progress moves; without one it pays a single atomic read per operation. Copies share it.
class ProgressInterest {
public:
    ProgressWatch watch() const {
        watchers_->fetch_add(1, std::memory_order_relaxed);
        return ProgressWatch{watchers_};
    }
    bool watched() const noexcept { return watchers_->load(std::memory_order_relaxed) != 0; }

private:
    std::shared_ptr<std::atomic<uint32_t>> watchers_ = std::make_shared<std::atomic<uint32_t>>(0);
};

struct ProgressAPI {
    virtual ~ProgressAPI() = default;
    /// Any thread, without waiting for the work.
    virtual Progress progress() const = 0;
};
}
