#include "Route.hpp"

#include <atomic>
#include <lattice-tools/Exception.hpp>

namespace Transfer {
namespace {
using Error = Lattice::Exception<Route>;
}

struct Route::Drain {
    CompletionSource done;
    std::atomic<std::size_t> left{};
    std::vector<Subscription> subscriptions;
};

Route::Route(SourceAPI& source, std::vector<RouteHop> hops, ExecutorAPI& executor) {
    if (hops.empty()) throw Error("A Route needs at least one hop");
    SourceAPI* from = &source;
    for (auto& hop : hops) {
        links_.push_back(std::make_unique<Link>(*from, hop.destination, hop.transport, executor, hop.options));
        from = &links_.back()->replica();
    }
    drained_ = std::make_shared<Drain>();
    drained_->left = links_.size();
    for (const auto& link : links_)
        drained_->subscriptions.push_back(link->drain().subscribe([drained = drained_] {
            if (drained->left.fetch_sub(1) != 1) return;
            // Taken out: the Drain no longer holds the callbacks that hold it.
            const auto finished = std::move(drained->subscriptions);
            drained->done.succeed();
        }));
}

Route::~Route() { close(); }

std::optional<ReadLease> Route::read() const { return links_.back()->read(); }

Subscription Route::followLatest(std::function<void(ReadLease)> callback) {
    return links_.back()->followLatest(std::move(callback));
}

std::exception_ptr Route::error() const {
    for (const auto& link : links_)
        if (auto failure = link->error()) return failure;
    return nullptr;
}

const Link& Route::hop(std::size_t index) const {
    if (index >= links_.size()) throw Error("A Route of {} hops has no hop {}", links_.size(), index);
    return *links_[index];
}

void Route::close() {
    for (const auto& link : links_) link->close();
}

Completion Route::drain() const { return drained_->done.completion(); }
}
