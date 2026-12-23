#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>

#include "Buffer.hpp"

namespace Data {

/// Базовая проверка совместимости типа `T` с WGSL `var<uniform>`.
template<class T>
concept WgslUniformCompatible = std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T> &&
                                !std::is_pointer_v<T> && !std::is_same_v<T, bool> && sizeof(T) >= 4;

namespace Detail {
constexpr uint64_t hashTypeKey(std::string_view key) noexcept {
    uint64_t hash = 0xcbf29ce484222325;
    for (char c : key) hash = (hash ^ uint8_t(c)) * 0x100000001b3;
    return hash;
}
} // namespace Detail

/// Мелкие разделяемые данные (параметры шага/алгоритмов или скалярные редукции) поверх
/// 1-частного `Data::Buffer`. Запись с host идёт через `set()` / `update()` (lock-free seqlock),
/// `Compute::Runtime` публикует изменения в `Transfer` при `dirty()` без поллинга.
template<WgslUniformCompatible T>
class Uniform {
public:
    static constexpr uint64_t StorageBytes = (sizeof(T) + 15u) & ~uint64_t{15u};

    explicit Uniform(T initial = {}, Transfer::PoolLimits limits = {.buffers = 2},
                     ResourceRole role = ResourceRole::State)
        : host_(initial), staged_(initial), buffer_({.parts = 1,
                                                     .bytes = StorageBytes,
                                                     .alignment = 16,
                                                     .schema = Detail::hashTypeKey(Lattice::typeKey<T>()),
                                                     .limits = limits,
                                                     .role = role}) {}

    const T& value() const noexcept { return host_; }
    void set(const T& value) noexcept {
        if (std::memcmp(&value, &host_, sizeof(T)) == 0) return;
        host_ = value;
        commit();
    }
    template<class F>
    void update(F&& fn) noexcept {
        T next = host_;
        fn(next);
        set(next);
    }
    T snapshot() const noexcept {
        T copy{};
        for (;;) {
            const uint64_t s1 = seq_.load(std::memory_order_acquire);
            if (s1 & 1u) continue;
            std::memcpy(&copy, &staged_, sizeof(T));
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint64_t s2 = seq_.load(std::memory_order_relaxed);
            if (s1 == s2) return copy;
        }
    }

    uint64_t hostRevision() const noexcept { return hostRevision_.load(std::memory_order_acquire); }
    uint64_t syncedRevision() const noexcept { return syncedRevision_; }
    bool dirty() const noexcept { return syncedRevision_ != hostRevision() || !buffer_.part(0).source().latest(); }
    std::span<const std::byte> bytes() const noexcept {
        return {reinterpret_cast<const std::byte*>(&staged_), sizeof(T)};
    }
    void markSynced() noexcept { syncedRevision_ = hostRevision(); }
    void markSynced(uint64_t rev) noexcept { syncedRevision_ = rev; }
    void loadBytes(std::span<const std::byte> src) {
        if (src.size() < sizeof(T))
            throw Lattice::Exception<Uniform>("uniform '{}' buffer too small: {} < {} bytes", Lattice::typeName<T>(),
                                              src.size(), sizeof(T));
        std::memcpy(&host_, src.data(), sizeof(T));
        seq_.fetch_add(1, std::memory_order_acq_rel);
        std::memcpy(&staged_, src.data(), sizeof(T));
        seq_.fetch_add(1, std::memory_order_release);
    }

    Buffer& buffer() noexcept { return buffer_; }
    const Buffer& buffer() const noexcept { return buffer_; }
    uint64_t id() const noexcept { return buffer_.id(); }
    std::shared_ptr<const std::atomic<bool>> aliveToken() const noexcept { return buffer_.aliveToken(); }

private:
    void commit() noexcept {
        seq_.fetch_add(1, std::memory_order_acq_rel);
        std::memcpy(&staged_, &host_, sizeof(T));
        seq_.fetch_add(1, std::memory_order_release);
        hostRevision_.fetch_add(1, std::memory_order_release);
    }

    T host_{};
    T staged_{};
    mutable std::atomic<uint64_t> seq_{0};
    std::atomic<uint64_t> hostRevision_{1};
    uint64_t syncedRevision_ = 0;
    Buffer buffer_;
};

} // namespace Data
