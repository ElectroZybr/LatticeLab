#include "Input.hpp"

#include <algorithm>
#include <vector>

namespace Transfer {

struct Input::State {
    State(SourceAPI& source, DomainAPI& domain, LinkOptions options)
        : domain(domain), link(source, domain.provider(), domain.transport(), domain.executor(), options) {
        updates = link.followLatest([this](ReadLease read) {
            current = std::make_shared<const ReadLease>(std::move(read));
            std::erase_if(readers, [](const auto& reader) { return reader.expired(); });
            readers.push_back(current);
        });
    }

    void close() {
        if (closed) return;
        closed = true;
        updates.reset();
        current.reset();
        link.close();
    }

    DomainAPI& domain;
    Link link;
    Subscription updates;
    std::shared_ptr<const ReadLease> current;
    std::vector<std::weak_ptr<const ReadLease>> readers;
    bool closed{};
};

Input::Input(SourceAPI& source, DomainAPI& domain, LinkOptions options)
    : state_(std::make_unique<State>(source, domain, options)) {}

Input::~Input() {
    if (state_) state_->close();
}

std::shared_ptr<const ReadLease> Input::latest() const { return state_->current; }

std::optional<ReadLease> Input::tryRead() const {
    auto current = latest();
    if (!current) return {};
    // current is an immutable ReadLease. Alias its shared owner instead of only
    // copying the snapshot state: Input::idle tracks this owner, not the allocation.
    const auto* snapshot = current->state_.get();
    return ReadLease{std::shared_ptr<const Detail::SnapshotState>{std::move(current), snapshot}};
}

TransferStats Input::stats() const { return state_->link.stats(); }

std::exception_ptr Input::error() const { return state_->closed ? nullptr : state_->link.error(); }

void Input::close() { state_->close(); }

bool Input::idle() const {
    state_->domain.progress();
    std::erase_if(state_->readers, [](const auto& reader) { return reader.expired(); });
    return state_->closed && state_->link.drain().status() != Completion::Status::Pending && state_->readers.empty();
}

}
