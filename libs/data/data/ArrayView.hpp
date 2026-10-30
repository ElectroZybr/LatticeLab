#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <span>
#include <type_traits>

#include <transfer/Types.hpp>
#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TypeName.hpp>

namespace Data {

/// Borrowed contiguous array. A typed local span needs no validation; bytes are checked
/// once at the boundary. The owner (or a read/write lease) must outlive every derived span.
template<class T>
class ArrayView {
    using Value = std::remove_const_t<T>;
    static_assert(std::is_trivially_copyable_v<Value> && std::is_standard_layout_v<Value>);
    static_assert(!std::is_volatile_v<T> && !std::is_pointer_v<Value> && !std::is_member_pointer_v<Value>);
    using Byte = std::conditional_t<std::is_const_v<T>, const std::byte, std::byte>;
    using Error = Lattice::Exception<ArrayView>;

public:
    explicit constexpr ArrayView(std::span<T> values) noexcept : values_(values) {}

    constexpr std::span<T> values() const noexcept { return values_; }
    constexpr size_t size() const noexcept { return values_.size(); }
    constexpr size_t size_bytes() const noexcept { return values_.size_bytes(); }
    static constexpr size_t stride() noexcept { return sizeof(Value); }

    /// Native-build schema, not a wire format: includes the full C++ type, size and
    /// alignment. const does not change the data layout. Cross-ABI transfer needs its own schema.
    static constexpr uint64_t schema() noexcept {
        uint64_t hash = 0xcbf29ce484222325;
        for (char c : std::string_view{"Data.Array/v1:"}) hash = (hash ^ uint8_t(c)) * 0x100000001b3;
        for (char c : Lattice::typeKey<Value>()) hash = (hash ^ uint8_t(c)) * 0x100000001b3;
        for (uint64_t value : {uint64_t(sizeof(Value)), uint64_t(alignof(Value))})
            for (unsigned shift = 0; shift < 64; shift += 8) hash = (hash ^ uint8_t(value >> shift)) * 0x100000001b3;
        return hash;
    }

    static size_t bytes(size_t count) {
        if (count > std::numeric_limits<size_t>::max() / sizeof(Value))
            throw Error("array of {} elements exceeds the address space", count);
        return count * sizeof(Value);
    }

    /// Map logical contiguous records to transfer bytes once, outside the element loop.
    static Transfer::ByteRange byteRange(size_t extent, size_t offset, size_t count) {
        if (offset > extent || count > extent - offset) throw Error("array region exceeds its extent");
        bytes(extent); // validate the complete layout as well as the selected range
        return {bytes(offset), bytes(count)};
    }

    static size_t count(uint64_t bytes, uint64_t storedSchema) {
        if (storedSchema != schema()) throw Error("array schema does not match '{}'", Lattice::typeKey<Value>());
        if (bytes > std::numeric_limits<size_t>::max() || bytes % sizeof(Value))
            throw Error("{} bytes do not contain whole addressable '{}' elements", bytes, Lattice::typeKey<Value>());
        return size_t(bytes / sizeof(Value));
    }

    /// Storage must contain live Value objects (e.g. typed owner memory or an allocation
    /// of implicit-lifetime values). Mapping never starts object lifetimes or copies bytes.
    static ArrayView fromBytes(std::span<Byte> data, uint64_t storedSchema) {
        const auto elements = count(data.size(), storedSchema);
        if (reinterpret_cast<uintptr_t>(data.data()) % alignof(Value))
            throw Error("array data is not aligned to {} bytes", alignof(Value));
        return ArrayView{std::span<T>{reinterpret_cast<T*>(data.data()), elements}};
    }

private:
    std::span<T> values_;
};

}
