#include "BufferPool.hpp"
#include <lattice-tools/Exception.hpp>
#include <mutex>
#include <utility>
#include <algorithm>

namespace Transfer {
using Error = Lattice::Exception<BufferPool>;
namespace Detail {
struct PoolState {
    PoolState(StorageProviderAPI& provider, Layout layout, PoolLimits limits)
        : provider(provider), layout(layout), limits(limits), charge(provider.allocationBytes(layout)),
          changed(std::make_shared<CompletionSource>()),
          closedError(std::make_exception_ptr(Error("Buffer pool closed"))) {}
    StorageProviderAPI& provider;
    Layout layout;
    PoolLimits limits;
    std::uint64_t charge;
    std::mutex mutex;
    PoolStats stats;
    std::vector<std::shared_ptr<StorageAPI>> free;
    std::shared_ptr<CompletionSource> changed;
    CompletionSource stopped;
    std::exception_ptr closedError;
    bool closed{};
};
}
BufferPool::BufferPool(StorageProviderAPI& provider, Layout layout, PoolLimits limits)
    : state_(std::make_shared<Detail::PoolState>(provider, layout, limits)) {
    layout.validate();
    if (!limits.buffers || state_->charge > limits.bytes || state_->charge < layout.bytes)
        throw Error("Pool cannot hold even one buffer with the requested layout");
    state_->free.reserve(limits.buffers);
}
BufferPool::~BufferPool() { close(); }
std::optional<WriteLease> BufferPool::acquire() {
    auto state = state_;
    std::shared_ptr<StorageAPI> allocation;
    {
        std::lock_guard lock(state->mutex);
        if (state->closed) return {};
        if (!state->free.empty()) {
            allocation = std::move(state->free.back());
            state->free.pop_back();
            ++state->stats.reuses;
        } else {
            if (state->stats.allocated >= state->limits.buffers || state->stats.bytes > state->limits.bytes ||
                state->charge > state->limits.bytes - state->stats.bytes)
                return {};
            // Provider allocation is synchronous, serialized with pool accounting.
            auto write = state->provider.allocate(state->layout);
            if (write.storage().domain() != state->provider.domain() || write.storage().layout() != state->layout ||
                write.storage().allocationBytes() != state->charge)
                throw Error("Provider returned incompatible pool storage");
            allocation = std::move(write.storage_);
            ++state->stats.allocated;
            ++state->stats.allocations;
            state->stats.bytes += state->charge;
        }
        state->stats.free = state->free.size();
    }
    auto* pointer = allocation.get();
    return WriteLease{std::shared_ptr<StorageAPI>{
                          pointer,
                          [state, allocation = std::move(allocation)](StorageAPI*) mutable noexcept {
                              std::shared_ptr<CompletionSource> changed;
                              {
                                  std::lock_guard lock(state->mutex);
                                  const bool keep = !state->closed && state->stats.allocated <= state->limits.buffers &&
                                                    state->stats.bytes <= state->limits.bytes;
                                  if (keep) {
                                      state->free.push_back(std::move(allocation));
                                      state->stats.free = state->free.size();
                                      changed = state->changed;
                                  } else {
                                      --state->stats.allocated;
                                      state->stats.bytes -= state->charge;
                                      if (!state->closed && state->stats.allocated < state->limits.buffers &&
                                          state->stats.bytes <= state->limits.bytes &&
                                          state->charge <= state->limits.bytes - state->stats.bytes)
                                          changed = state->changed;
                                  }
                              }
                              allocation.reset();
                              if (changed) changed->succeed();
                          }},
                      WriteLease::Pooled{}, state.get()};
}
Completion BufferPool::available() const {
    std::lock_guard lock(state_->mutex);
    if (state_->closed) return state_->stopped.completion();
    if (!state_->free.empty() ||
        (state_->stats.allocated < state_->limits.buffers && state_->stats.bytes <= state_->limits.bytes &&
         state_->charge <= state_->limits.bytes - state_->stats.bytes))
        return {};
    if (state_->changed->completion().status() != Completion::Status::Pending)
        state_->changed = std::make_shared<CompletionSource>();
    return state_->changed->completion();
}
PoolStats BufferPool::stats() const {
    std::lock_guard lock(state_->mutex);
    return state_->stats;
}
PoolLimits BufferPool::limits() const {
    std::lock_guard lock(state_->mutex);
    return state_->limits;
}
void BufferPool::setLimits(PoolLimits limits) {
    if (!limits.buffers || state_->charge > limits.bytes)
        throw Error("Pool cannot hold even one buffer with the requested limits");
    std::vector<std::shared_ptr<StorageAPI>> freed;
    std::shared_ptr<CompletionSource> changed;
    {
        std::lock_guard lock(state_->mutex);
        state_->limits = limits;
        while (!state_->free.empty() &&
               (state_->stats.allocated > state_->limits.buffers || state_->stats.bytes > state_->limits.bytes)) {
            freed.push_back(std::move(state_->free.back()));
            state_->free.pop_back();
            --state_->stats.allocated;
            state_->stats.bytes -= state_->charge;
        }
        state_->stats.free = state_->free.size();
        if (!state_->closed &&
            (!state_->free.empty() ||
             (state_->stats.allocated < state_->limits.buffers && state_->stats.bytes <= state_->limits.bytes &&
              state_->charge <= state_->limits.bytes - state_->stats.bytes)))
            changed = state_->changed;
    }
    freed.clear();
    if (changed) changed->succeed();
}
void BufferPool::releaseIdle() {
    std::vector<std::shared_ptr<StorageAPI>> freed;
    std::shared_ptr<CompletionSource> changed;
    {
        std::lock_guard lock(state_->mutex);
        if (state_->free.empty()) return;
        freed.swap(state_->free);
        state_->stats.allocated -= freed.size();
        state_->stats.bytes -= freed.size() * state_->charge;
        state_->stats.free = 0;
        if (!state_->closed && state_->stats.allocated < state_->limits.buffers &&
            state_->stats.bytes <= state_->limits.bytes && state_->charge <= state_->limits.bytes - state_->stats.bytes)
            changed = state_->changed;
    }
    freed.clear();
    if (changed) changed->succeed();
}
void BufferPool::close() {
    std::vector<std::shared_ptr<StorageAPI>> freed;
    std::shared_ptr<CompletionSource> changed;
    {
        std::lock_guard lock(state_->mutex);
        if (state_->closed) return;
        state_->closed = true;
        freed.swap(state_->free);
        state_->stats.allocated -= freed.size();
        state_->stats.bytes -= freed.size() * state_->charge;
        state_->stats.free = 0;
        changed = state_->changed;
    }
    freed.clear();
    changed->fail(state_->closedError);
    state_->stopped.fail(state_->closedError);
}
Layout BufferPool::layout() const { return state_->layout; }
bool BufferPool::owns(const WriteLease& write) const { return write.poolIdentity_ == state_.get(); }
std::size_t BufferPool::capacity() const {
    std::lock_guard lock(state_->mutex);
    return state_->charge ? static_cast<std::size_t>(
                                std::min<std::uint64_t>(state_->limits.buffers, state_->limits.bytes / state_->charge))
                          : state_->limits.buffers;
}
}
