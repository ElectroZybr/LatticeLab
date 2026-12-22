#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include <transfer/Versions.hpp>

#include "Buffer.hpp"
#include "Schema.hpp"

namespace Data {

/// Владеющий массив без привязки к домену: версии ведёт `Transfer::Versions`, память выбирает
/// писатель при `write(domain)`. Доступ к байтам версии — через `Data::Cpu` или `Data::Wgpu`.
template<class T>
class Array {
    static_assert(!std::is_const_v<T> && !std::is_volatile_v<T>);

public:
    explicit Array(size_t count, Transfer::PoolLimits limits = {.buffers = 2})
        : Array(Transfer::uniqueDataset(), count, limits) {}
    Array(Transfer::DatasetId dataset, size_t count, Transfer::PoolLimits limits = {.buffers = 2})
        : id_(Detail::nextResourceId()), alive_(std::make_shared<std::atomic<bool>>(true)), size_(count),
          versions_(dataset, layout(count), limits) {}
    ~Array() {
        alive_->store(false, std::memory_order_release);
        close();
    }
    Array(const Array&) = delete;
    Array& operator=(const Array&) = delete;

    uint64_t id() const noexcept { return id_; }
    std::shared_ptr<const std::atomic<bool>> aliveToken() const noexcept { return alive_; }

    static Transfer::Layout layout(size_t count) { return ArraySchema<T>::layout(count); }
    size_t size() const noexcept { return size_; }
    const Transfer::Layout& layout() const noexcept { return versions_.layout(); }

    std::optional<Transfer::WriteLease> write(Transfer::DomainAPI& domain) { return versions_.write(domain); }
    Transfer::Snapshot publish(Transfer::WriteLease lease, Async::Completion produced = {}) {
        return versions_.publish(std::move(lease), std::move(produced));
    }
    Transfer::Delivery read(const Transfer::Snapshot& version, Transfer::DomainAPI& domain) {
        return versions_.read(version, domain);
    }
    /// Последняя готовая версия; пусто до первой публикации и пока производитель Pending.
    std::optional<Transfer::ReadLease> read() const {
        const auto snapshot = versions_.source().latest();
        if (!snapshot || snapshot->produced().status() == Async::Completion::Status::Pending) return std::nullopt;
        return snapshot->read();
    }
    /// Новая длина следующих версий; прежние версии сохраняют свой размер.
    void relayout(size_t count) {
        const auto next = layout(count);
        size_ = count;
        versions_.relayout(next);
    }

    Async::Completion whenWritable(Transfer::DomainAPI& domain) { return versions_.whenWritable(domain); }
    Transfer::PoolStats poolStats(Transfer::DomainAPI& domain) const { return versions_.poolStats(domain); }
    void close() { versions_.close(); }
    bool idle() const { return versions_.idle(); }

    Transfer::Versions& versions() noexcept { return versions_; }
    const Transfer::Versions& versions() const noexcept { return versions_; }
    Transfer::SourceAPI& source() noexcept { return versions_.source(); }
    const Transfer::SourceAPI& source() const noexcept { return versions_.source(); }

private:
    uint64_t id_;
    std::shared_ptr<std::atomic<bool>> alive_;
    size_t size_;
    Transfer::Versions versions_;
};

} // namespace Data
