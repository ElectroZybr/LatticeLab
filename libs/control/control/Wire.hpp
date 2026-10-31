#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <lattice-tools/Exception.hpp>

/**
 @file Wire.hpp
 @brief Binary encoding of control messages: fixed-width little-endian numbers, sized strings.

 A message starts with its type (u16); the type fixes the order of the fields, so no value
 carries its own type. Reader refuses truncated input and, through `finish`, bytes left over.
*/

namespace Control {

using Bytes = std::vector<std::byte>;

class Writer {
    Bytes& out_;

    template<class T>
    void unsigned_(T value) {
        for (size_t i = 0; i < sizeof(T); ++i) out_.push_back(std::byte(value >> (8 * i)));
    }

public:
    explicit Writer(Bytes& out) : out_(out) {}

    void u8(uint8_t value) { unsigned_(value); }
    void u16(uint16_t value) { unsigned_(value); }
    void u32(uint32_t value) { unsigned_(value); }
    void u64(uint64_t value) { unsigned_(value); }
    void i64(int64_t value) { unsigned_(static_cast<uint64_t>(value)); }
    void f64(double value) { unsigned_(std::bit_cast<uint64_t>(value)); }
    void boolean(bool value) { u8(value ? 1 : 0); }

    void bytes(std::span<const std::byte> value) {
        u32(static_cast<uint32_t>(value.size()));
        out_.insert(out_.end(), value.begin(), value.end());
    }

    void string(std::string_view value) { bytes(std::as_bytes(std::span{value})); }
};

class Reader {
    std::span<const std::byte> in_;
    size_t at_ = 0;

    std::span<const std::byte> take(size_t size) {
        if (in_.size() - at_ < size)
            throw Lattice::Exception<Reader>("truncated: {} bytes at {} of {}", size, at_, in_.size());
        auto part = in_.subspan(at_, size);
        at_ += size;
        return part;
    }

    template<class T>
    T unsigned_() {
        T value = 0;
        auto part = take(sizeof(T));
        for (size_t i = 0; i < sizeof(T); ++i) value |= static_cast<T>(std::to_integer<T>(part[i]) << (8 * i));
        return value;
    }

public:
    explicit Reader(std::span<const std::byte> in) : in_(in) {}

    uint8_t u8() { return unsigned_<uint8_t>(); }
    uint16_t u16() { return unsigned_<uint16_t>(); }
    uint32_t u32() { return unsigned_<uint32_t>(); }
    uint64_t u64() { return unsigned_<uint64_t>(); }
    int64_t i64() { return static_cast<int64_t>(u64()); }
    double f64() { return std::bit_cast<double>(u64()); }

    bool boolean() {
        const auto value = u8();
        if (value > 1) throw Lattice::Exception<Reader>("{} is not a bool", value);
        return value == 1;
    }

    std::span<const std::byte> bytes() { return take(u32()); }

    std::string string() {
        auto part = bytes();
        return {reinterpret_cast<const char*>(part.data()), part.size()};
    }

    /// A count of items that follow, each at least `itemSize` bytes: a corrupt count
    /// fails here instead of reserving gigabytes.
    uint32_t count(size_t itemSize = 1) {
        const auto value = u32();
        if (itemSize && value > (in_.size() - at_) / itemSize)
            throw Lattice::Exception<Reader>("{} items do not fit in {} bytes", value, in_.size() - at_);
        return value;
    }

    size_t remaining() const noexcept { return in_.size() - at_; }

    /// Everything left: a payload that ends the message needs no length.
    std::span<const std::byte> rest() { return take(remaining()); }

    /// The message is read whole: bytes left over mean another layout.
    void finish() const {
        if (at_ != in_.size()) throw Lattice::Exception<Reader>("{} bytes left over", in_.size() - at_);
    }
};

/// A message of `type` whose fields are what `encode(Writer&)` writes.
template<class Encode>
Bytes message(uint16_t type, Encode&& encode) {
    Bytes out;
    Writer writer{out};
    writer.u16(type);
    encode(writer);
    return out;
}

}
