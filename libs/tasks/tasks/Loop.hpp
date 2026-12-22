#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>

#include <Lattice/kernel/PipelineAPI.hpp>
#include <async/Job.hpp>

#include "Queue.hpp"

namespace Tasks {

/// Повторяет шаг на потоке-владельце очереди и между шагами выполняет её команды: раз в
/// период, а во время прогона `runSteps` — подряд. Без `run` шаги идут сразу у вызывающего.
class Loop final {
public:
    Loop(Lattice::PipelineAPI& step, Queue& commands, std::chrono::milliseconds period = std::chrono::milliseconds(16),
         std::function<void()> onStep = {})
        : step_(step), commands_(commands), period_(period), onStep_(std::move(onStep)) {}

    /// Незаконченный прогон кончается отказом: сохранённая работа не ждёт вечно.
    ~Loop() { finish("loop destroyed"); }

    /// Один шаг на потоке-владельце: из `run` или командой. Исключение шага — отказ прогона.
    void step() {
        try {
            step_.run();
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
        commands_.beginServing();
        try {
            auto next = std::chrono::steady_clock::now();
            while (!stop_) {
                settle();
                if (running())
                    commands_.runUntil(std::chrono::steady_clock::now(), [this] { return stop_.load(); });
                else
                    commands_.runUntil(next, [this] { return stop_ || running(); });
                if (stop_) break;
                step();
                next = std::chrono::steady_clock::now() + period_;
            }
        } catch (...) {
            commands_.endServing();
            throw;
        }
        finish("loop stopped");
        commands_.endServing();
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

    Lattice::PipelineAPI& step_;
    Queue& commands_;
    std::chrono::milliseconds period_;
    std::function<void()> onStep_;
    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> steps_{0};
    std::shared_ptr<Run> run_;
    Async::Job job_;
};

}
