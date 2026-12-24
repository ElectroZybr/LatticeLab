#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>

#include <async/Job.hpp>

#include "Queue.hpp"

namespace Tasks {

/// Повторяет шаг на потоке-владельце очереди и между шагами выполняет её команды: раз в
/// период (0 — без ожидания, на паузе — только команды и `runSteps`), а во время прогона
/// `runSteps` — подряд. Без `run` шаги идут сразу у вызывающего.
class Loop final {
public:
    using Duration = std::chrono::nanoseconds;

    Loop(std::function<void()> step, Queue& commands, Duration period = std::chrono::milliseconds(16),
         std::function<void()> onStep = {})
        : step_(std::move(step)), commands_(commands), periodNs_(std::max<int64_t>(0, period.count())),
          onStep_(std::move(onStep)) {}

    /// Незаконченный прогон кончается отказом: сохранённая работа не ждёт вечно.
    ~Loop() { finish("loop destroyed"); }

    /// Один шаг на потоке-владельце: из `run` или командой. Исключение шага — отказ прогона.
    void step() {
        try {
            if (step_) step_();
        } catch (...) {
            finish(std::current_exception());
            throw;
        }
        ++steps_;
        if (onStep_) onStep_();
        if (running() && ++run_->done == run_->total) finish();
    }

    /// Работа из `count` шагов подряд, без ожидания периода; новый прогон отменяет прежний.
    /// Работа живёт в цикле до следующего прогона.
    const Async::Job& runSteps(uint64_t count) {
        finish("replaced by a new run");
        run_ = std::make_shared<Run>(count);
        job_ = {run_->finished.completion(), run_, [run = std::weak_ptr<Run>(run_)] {
                    if (const auto alive = run.lock()) alive->cancelled = true;
                }};
        if (!count) finish();
        if (!commands_.serving()) {
            while (running()) step();
            settle();
        }
        return job_;
    }

    /// Сервис: шагает до `requestStop`.
    /// Исключение шага кончает сервис, но не очередь: дальше команды идут у вызывающих, а не ждут
    /// ушедший поток.
    void run() {
        using Clock = std::chrono::steady_clock;
        commands_.beginServing();
        try {
            auto next = Clock::now();
            auto lastStep = next;
            bool stepped = false;
            auto reschedule = [&](Clock::time_point now) {
                const auto p = period();
                next = p <= Duration::zero() ? now : lastStep + p;
            };
            while (!stop_) {
                settle();
                const uint64_t ver = paceVersion_.load(std::memory_order_acquire);
                const auto wake = [this, ver] {
                    return stop_.load(std::memory_order_acquire) || running() ||
                           paceVersion_.load(std::memory_order_acquire) != ver;
                };
                if (running()) {
                    commands_.runUntil(Clock::now(), [this] { return stop_.load(std::memory_order_acquire); });
                } else if (paused_.load(std::memory_order_acquire)) {
                    commands_.runUntil(Clock::time_point::max(), wake);
                    if (stepped) reschedule(Clock::now());
                    continue;
                } else {
                    const auto p = period();
                    commands_.runUntil(p <= Duration::zero() ? Clock::now() : next, wake);
                    if (stop_) break;
                    if (running() || paceVersion_.load(std::memory_order_acquire) != ver) {
                        if (stepped) reschedule(Clock::now());
                        continue;
                    }
                }
                if (stop_) break;
                const auto stepStart = Clock::now();
                step();
                const auto now = Clock::now();
                lastStep = stepStart;
                stepped = true;
                const auto p = period();
                if (p <= Duration::zero()) {
                    next = now;
                } else {
                    const auto base = (stepStart >= next && stepStart - next <= p) ? next : stepStart;
                    next = std::max(base + p, now);
                }
            }
        } catch (...) {
            commands_.endServing();
            throw;
        }
        finish("loop stopped");
        commands_.endServing();
    }

    Duration period() const noexcept { return Duration(periodNs_.load(std::memory_order_acquire)); }

    void setPeriod(Duration period) noexcept {
        periodNs_.store(std::max<int64_t>(0, period.count()), std::memory_order_release);
        paceVersion_.fetch_add(1, std::memory_order_acq_rel);
        commands_.wake();
    }

    bool paused() const noexcept { return paused_.load(std::memory_order_acquire); }

    void setPaused(bool value) noexcept {
        paused_.store(value, std::memory_order_release);
        paceVersion_.fetch_add(1, std::memory_order_acq_rel);
        commands_.wake();
    }

    void requestStop() {
        stop_ = true;
        commands_.wake();
    }

    uint64_t steps() const noexcept { return steps_; }

private:
    struct Run final : Async::ProgressAPI {
        explicit Run(uint64_t total) : total(total) {}
        Async::Progress progress() const override {
            const uint64_t steps = done;
            return {.phase = cancelled       ? "cancelled"
                             : steps < total ? "run"
                                             : "done",
                    .done = steps,
                    .total = total,
                    .unit = "steps"};
        }
        const uint64_t total;
        std::atomic<uint64_t> done{0};
        std::atomic<bool> cancelled{false};
        Async::CompletionSource finished;
    };

    bool running() const noexcept { return run_ && !run_->cancelled; }
    void settle() {
        if (run_ && run_->cancelled) finish("cancelled");
    }
    /// Разрешает текущий прогон: без ошибки — успех; работа остаётся у держателей `job_`.
    void finish(std::exception_ptr error = {}) {
        if (!run_) return;
        if (error)
            run_->finished.fail(std::move(error));
        else
            run_->finished.succeed();
        run_.reset();
    }
    void finish(const char* reason) {
        if (run_) finish(std::make_exception_ptr(std::runtime_error(reason)));
    }

    std::function<void()> step_;
    Queue& commands_;
    std::atomic<int64_t> periodNs_{0};
    std::atomic<bool> paused_{false};
    std::atomic<uint64_t> paceVersion_{0};
    std::function<void()> onStep_;
    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> steps_{0};
    std::shared_ptr<Run> run_;
    Async::Job job_;
};

}
