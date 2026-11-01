#pragma once

#include <functional>
#include <memory>
#include <utility>

#include "Completion.hpp"
#include "Progress.hpp"

namespace Async {

/// Работа с объёмом: готова ли, сколько сделано, отменить. Копии делят одну работу;
/// прогресс строится, только когда его спрашивают.
class Job {
public:
    Job() = default; // пустая: уже готова, без прогресса
    Job(Completion completion, std::shared_ptr<const ProgressAPI> progress, std::function<void()> cancel = {})
        : completion_(std::move(completion)), progress_(std::move(progress)), cancel_(std::move(cancel)) {}

    const Completion& completion() const noexcept { return completion_; }
    /// Из любого потока, без ожидания работы; у работы без прогресса — пустой.
    Progress progress() const { return progress_ ? progress_->progress() : Progress{}; }
    /// Просьба остановиться; чем кончилась работа, скажет completion().
    void requestCancel() const {
        if (cancel_) cancel_();
    }

private:
    Completion completion_;
    std::shared_ptr<const ProgressAPI> progress_;
    std::function<void()> cancel_;
};

}
