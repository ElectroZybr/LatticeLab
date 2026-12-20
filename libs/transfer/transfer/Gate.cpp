#include "Gate.hpp"

#include <lattice-tools/Exception.hpp>

namespace Transfer {

Gate::Gate(SourceAPI& upstream) : upstream_(upstream) {}

Gate::~Gate() { close(); }

std::optional<Snapshot> Gate::latest() const {
    std::lock_guard lock(mutex_);
    return closed_ ? std::nullopt : latest_;
}

ChangePlan Gate::changesSince(Stamp base, const Snapshot& target) const { return upstream_.changesSince(base, target); }

Subscription Gate::subscribe(std::function<void()> changed) {
    if (!changed) throw Lattice::Exception<Gate>("Empty gate subscriber callback");
    auto observer = std::make_shared<Async::Observer>();
    observer->callback = std::move(changed);
    {
        std::lock_guard lock(mutex_);
        if (closed_) throw Lattice::Exception<Gate>("Gate closed");
        std::erase_if(observers_, [](const auto& weak) { return weak.expired(); });
        observers_.push_back(observer);
    }
    return Subscription{std::move(observer)};
}

bool Gate::isClosed() const {
    std::lock_guard lock(mutex_);
    return closed_;
}

void Gate::commit() {
    if (auto latest = upstream_.latest()) publish(std::move(*latest));
}

void Gate::publish(Snapshot snapshot) {
    std::vector<std::weak_ptr<Async::Observer>> observers;
    {
        std::lock_guard lock(mutex_);
        if (closed_ || (latest_ && latest_->stamp() == snapshot.stamp())) return;
        latest_ = std::move(snapshot);
        observers = observers_;
    }
    notify(observers);
}

void Gate::close() {
    std::vector<std::weak_ptr<Async::Observer>> observers;
    {
        std::lock_guard lock(mutex_);
        if (closed_) return;
        closed_ = true;
        latest_.reset();
        observers = std::move(observers_);
        observers_.clear();
    }
    notify(observers);
}

void Gate::notify(const std::vector<std::weak_ptr<Async::Observer>>& observers) {
    for (const auto& weak : observers)
        if (const auto observer = weak.lock()) (void)Async::invoke(observer);
}

} // namespace Transfer
