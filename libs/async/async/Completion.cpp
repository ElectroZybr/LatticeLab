#include "Completion.hpp"

#include <lattice-tools/Exception.hpp>
#include <algorithm>
#include <mutex>
#include <vector>

namespace Async {
using Error = Lattice::Exception<Completion>;
namespace Detail {
struct CompletionState {
    std::mutex mutex;
    Completion::Status status{Completion::Status::Pending};
    std::exception_ptr error, observerError;
    std::vector<std::weak_ptr<Observer>> observers;
    std::size_t sweepAt{64};
    std::vector<std::shared_ptr<const void>> pins;
};

static void notify(std::shared_ptr<CompletionState> state, const std::shared_ptr<Observer>& observer) {
    std::function<void()> callback;
    {
        std::lock_guard lock(observer->mutex);
        callback = std::move(observer->callback);
    }
    if (!callback) return;
    try {
        callback();
    } catch (...) {
        std::lock_guard lock(state->mutex);
        if (!state->observerError) state->observerError = std::current_exception();
    }
}
}

Subscription::Subscription(std::shared_ptr<Observer> observer) : observer_(std::move(observer)) {}
Subscription& Subscription::operator=(Subscription&& other) noexcept {
    if (this != &other) {
        reset();
        observer_ = std::move(other.observer_);
    }
    return *this;
}
Subscription::~Subscription() { reset(); }
void Subscription::reset() {
    auto observer = std::move(observer_);
    if (!observer) return;
    std::function<void()> removed;
    {
        std::lock_guard lock(observer->mutex);
        removed = std::move(observer->callback);
    }
}
Completion::Completion() : state_(std::make_shared<Detail::CompletionState>()) { state_->status = Status::Ready; }
Completion::Completion(std::shared_ptr<Detail::CompletionState> state) : state_(std::move(state)) {}
Completion::Status Completion::status() const {
    std::lock_guard lock(state_->mutex);
    return state_->status;
}
void Completion::requireReady() const {
    std::exception_ptr error;
    {
        std::lock_guard lock(state_->mutex);
        if (state_->status == Status::Pending) throw Error("Producer is still pending");
        error = state_->error;
    }
    if (error) std::rethrow_exception(error);
}
Subscription Completion::subscribe(std::function<void()> callback) const {
    if (!callback) throw Error("Empty completion callback");
    auto observer = std::make_shared<Observer>();
    observer->callback = std::move(callback);
    bool notify;
    {
        std::lock_guard lock(state_->mutex);
        notify = state_->status != Status::Pending;
        if (!notify) {
            // Cancelled subscriptions must not grow a long-lived pending event indefinitely.
            if (state_->observers.size() >= state_->sweepAt) {
                std::erase_if(state_->observers, [](const auto& p) { return p.expired(); });
                state_->sweepAt = std::max(std::size_t{64}, state_->observers.size() * 2);
            }
            state_->observers.push_back(observer);
        }
    }
    if (notify) Detail::notify(state_, observer);
    return Subscription{std::move(observer)};
}
std::exception_ptr Completion::observerError() const {
    std::lock_guard lock(state_->mutex);
    return state_->observerError;
}
void Completion::retain(std::shared_ptr<const void> pin) const {
    std::lock_guard lock(state_->mutex);
    if (state_->status == Status::Pending) state_->pins.push_back(std::move(pin));
}
CompletionSource::CompletionSource()
    : state_(std::make_shared<Detail::CompletionState>()),
      abandoned_(std::make_exception_ptr(Error("Producer abandoned completion"))) {}
CompletionSource::~CompletionSource() { finish(abandoned_); }
Completion CompletionSource::completion() const { return Completion{state_}; }
bool CompletionSource::succeed() { return finish({}); }
bool CompletionSource::fail(std::exception_ptr error) {
    if (!error) throw Error("Failure requires an exception");
    return finish(std::move(error));
}
bool CompletionSource::finish(std::exception_ptr error) {
    // A callback may release the object that owns this CompletionSource.
    const auto state = state_;
    std::vector<std::weak_ptr<Observer>> observers;
    std::vector<std::shared_ptr<const void>> pins;
    {
        std::lock_guard lock(state->mutex);
        if (state->status != Completion::Status::Pending) return false;
        state->error = error;
        state->status = error ? Completion::Status::Failed : Completion::Status::Ready;
        observers.swap(state->observers);
        pins.swap(state->pins);
    }
    // Never destroy backend resources or user callbacks under the completion lock.
    pins.clear();
    for (const auto& weak : observers)
        if (auto observer = weak.lock()) Detail::notify(state, observer);
    return true;
}
}
