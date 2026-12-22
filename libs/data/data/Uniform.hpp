#pragma once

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
/// 1-частного `Data::Buffer` без зависимости от `Compute::Runtime&` или `DomainAPI&` при создании.
template<WgslUniformCompatible T>
class Uniform {
public:
    static constexpr uint64_t StorageBytes = (sizeof(T) + 15u) & ~uint64_t{15u};

    explicit Uniform(T initial = {}, Transfer::PoolLimits limits = {.buffers = 2},
                     ResourceRole role = ResourceRole::State)
        : value_(initial), buffer_({.parts = 1,
                                    .bytes = StorageBytes,
                                    .alignment = 16,
                                    .schema = Detail::hashTypeKey(Lattice::typeKey<T>()),
                                    .limits = limits,
                                    .role = role}) {}

    const T& value() const noexcept { return value_; }
    void set(const T& value) noexcept {
        value_ = value;
        ++hostRevision_;
    }

    uint64_t hostRevision() const noexcept { return hostRevision_; }
    uint64_t syncedRevision() const noexcept { return syncedRevision_; }
    bool dirty() const noexcept { return syncedRevision_ != hostRevision_ || !buffer_.part(0).source().latest(); }
    std::span<const std::byte> bytes() const noexcept {
        return {reinterpret_cast<const std::byte*>(&value_), sizeof(T)};
    }
    void markSynced() noexcept { syncedRevision_ = hostRevision_; }
    void loadBytes(std::span<const std::byte> src) {
        if (src.size() < sizeof(T))
            throw Lattice::Exception<Uniform>("uniform '{}' buffer too small: {} < {} bytes", Lattice::typeName<T>(),
                                              src.size(), sizeof(T));
        std::memcpy(&value_, src.data(), sizeof(T));
    }

    Buffer& buffer() noexcept { return buffer_; }
    const Buffer& buffer() const noexcept { return buffer_; }
    uint64_t id() const noexcept { return buffer_.id(); }
    std::shared_ptr<const std::atomic<bool>> aliveToken() const noexcept { return buffer_.aliveToken(); }

private:
    T value_{};
    uint64_t hostRevision_ = 1;
    uint64_t syncedRevision_ = 0;
    Buffer buffer_;
};

} // namespace Data
