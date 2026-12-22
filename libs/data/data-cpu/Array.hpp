#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

#include <data/Schema.hpp>
#include <lattice-tools/Exception.hpp>
#include <transfer/Types.hpp>

namespace Data {
template<class T>
class Array;
}

namespace Data::Cpu {

/// Невладеющий CPU-доступ к непрерывному массиву; байты проверяются один раз, на границе.
template<class T>
class Array {
    using Value = std::remove_const_t<T>;
    using Byte = std::conditional_t<std::is_const_v<T>, const std::byte, std::byte>;
    using Error = Lattice::Exception<Array>;

public:
    using Resource = Data::Array<Value>;
    using ReduceValue = Value;
    explicit constexpr Array(std::span<T> values) noexcept : values_(values) {}

    constexpr std::span<T> values() noexcept
        requires(!std::is_const_v<T>)
    {
        return values_;
    }
    constexpr std::span<const Value> values() const noexcept { return values_; }
    constexpr size_t size() const noexcept { return values_.size(); }
    constexpr size_t size_bytes() const noexcept { return values_.size_bytes(); }
    static constexpr size_t stride() noexcept { return sizeof(Value); }

    static constexpr uint64_t schema() noexcept { return Data::ArraySchema<T>::schema(); }
    static size_t bytes(size_t count) { return Data::ArraySchema<T>::bytes(count); }
    static Transfer::Layout layout(size_t count) { return Data::ArraySchema<T>::layout(count); }
    static Transfer::ByteRange byteRange(size_t extent, size_t offset, size_t count) {
        return Data::ArraySchema<T>::byteRange(extent, offset, count);
    }
    static size_t count(uint64_t bytes, uint64_t storedSchema) {
        return Data::ArraySchema<T>::count(bytes, storedSchema);
    }

    /// В памяти уже должны лежать живые объекты Value: отображение их не создаёт.
    static Array fromBytes(std::span<Byte> data, uint64_t storedSchema) {
        const auto elements = count(data.size(), storedSchema);
        if (reinterpret_cast<uintptr_t>(data.data()) % alignof(Value))
            throw Error("array data is not aligned to {} bytes", alignof(Value));
        return Array{std::span<T>{reinterpret_cast<T*>(data.data()), elements}};
    }

private:
    std::span<T> values_;
};

} // namespace Data::Cpu
