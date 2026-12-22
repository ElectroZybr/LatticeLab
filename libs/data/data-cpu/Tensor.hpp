#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <type_traits>

#include <data/Halo.hpp>
#include <data/Tensor.hpp>
#include <lattice-tools/Exception.hpp>

namespace Data::Cpu {

/// Невладеющий CPU-вид регулярного тензора (сетки) ранга `Rank`.
template<class T, size_t Rank>
class Tensor {
    using Value = std::remove_const_t<T>;
    using Byte = std::conditional_t<std::is_const_v<T>, const std::byte, std::byte>;
    using Error = Lattice::Exception<Tensor>;

    static uint64_t computeElements(const std::array<uint32_t, Rank>& dims) {
        uint64_t n = 1;
        for (uint32_t d : dims) {
            if (d > 0 && n > std::numeric_limits<uint64_t>::max() / d)
                throw Error("tensor dimensions overflow uint64_t");
            n *= d;
        }
        return n;
    }

public:
    using Resource = Data::Tensor<Value, Rank>;
    using ReduceValue = Value;
    Tensor() = default;
    Tensor(T* data, std::array<uint32_t, Rank> dims) : data_(data), dims_(dims) {
        const uint64_t n = computeElements(dims_);
        if (n > std::numeric_limits<size_t>::max()) throw Error("tensor element count overflows size_t");
        size_ = size_t(n);
    }
    Tensor(Byte* raw, size_t bytes, std::array<uint32_t, Rank> dims) : Tensor(reinterpret_cast<T*>(raw), dims) {
        if (raw && (reinterpret_cast<uintptr_t>(raw) % alignof(Value) != 0))
            throw Error("tensor data is not aligned to {} bytes", alignof(Value));
        if (size_ > std::numeric_limits<size_t>::max() / sizeof(Value))
            throw Error("tensor byte size overflows size_t");
        if (bytes < size_ * sizeof(Value))
            throw Error("tensor buffer too small: {} < {} bytes", bytes, size_ * sizeof(Value));
    }

    T* data() noexcept
        requires(!std::is_const_v<T>)
    {
        return data_;
    }
    const Value* data() const noexcept { return data_; }
    const std::array<uint32_t, Rank>& dims() const noexcept { return dims_; }
    uint32_t extent(size_t axis) const { return dims_.at(axis); }
    size_t size() const noexcept { return size_; }
    std::span<T> span() noexcept
        requires(!std::is_const_v<T>)
    {
        return {data_, size_};
    }
    std::span<const Value> span() const noexcept { return {data_, size_}; }

    T& operator()(size_t i0)
        requires(!std::is_const_v<T> && Rank == 1)
    {
        return data_[i0];
    }
    const Value& operator()(size_t i0) const
        requires(Rank == 1)
    {
        return data_[i0];
    }

    T& operator()(size_t i0, size_t i1)
        requires(!std::is_const_v<T> && Rank == 2)
    {
        return data_[i0 * dims_[1] + i1];
    }
    const Value& operator()(size_t i0, size_t i1) const
        requires(Rank == 2)
    {
        return data_[i0 * dims_[1] + i1];
    }

    T& operator()(size_t i0, size_t i1, size_t i2)
        requires(!std::is_const_v<T> && Rank == 3)
    {
        return data_[(i0 * dims_[1] + i1) * dims_[2] + i2];
    }
    const Value& operator()(size_t i0, size_t i1, size_t i2) const
        requires(Rank == 3)
    {
        return data_[(i0 * dims_[1] + i1) * dims_[2] + i2];
    }

    T& operator()(size_t i0, size_t i1, size_t i2, size_t i3)
        requires(!std::is_const_v<T> && Rank == 4)
    {
        return data_[((i0 * dims_[1] + i1) * dims_[2] + i2) * dims_[3] + i3];
    }
    const Value& operator()(size_t i0, size_t i1, size_t i2, size_t i3) const
        requires(Rank == 4)
    {
        return data_[((i0 * dims_[1] + i1) * dims_[2] + i2) * dims_[3] + i3];
    }

private:
    T* data_ = nullptr;
    std::array<uint32_t, Rank> dims_{};
    size_t size_ = 0;
};

/// Упаковывает прямоугольный срез `box` из регулярного тензора (Rank 2 или 3) в пакет `SlicePacket<T>`.
template<class T, size_t Rank>
uint64_t packSlice(const Tensor<T, Rank>& src, SliceBox box, std::span<std::byte> dstPacket) {
    using Value = std::remove_const_t<T>;
    using Error = Lattice::Exception<Tensor<T, Rank>>;
    static_assert(Rank == 2 || Rank == 3, "packSlice supports 2D and 3D tensors");
    for (size_t d = 0; d < Rank; ++d) {
        if (uint64_t(box.offset[d]) + box.extent[d] > src.extent(d))
            throw Error("packSlice box axis {} [{}, +{}) exceeds extent {}", d, box.offset[d], box.extent[d],
                        src.extent(d));
    }
    if constexpr (Rank == 2) {
        if (box.extent[2] > 1) throw Error("packSlice 2D box extent[2] must be <= 1 (got {})", box.extent[2]);
    }
    const uint32_t e0 = box.extent[0];
    const uint32_t e1 = box.extent[1];
    const uint32_t e2 = Rank == 3 ? box.extent[2] : 1u;
    const uint64_t count = uint64_t(e0) * e1 * e2;
    if (count > std::numeric_limits<uint32_t>::max()) throw Error("packSlice element count overflows uint32_t");
    const uint64_t totalBytes = SlicePacket<Value>::packetBytes(size_t(count));
    if (dstPacket.size() < totalBytes)
        throw Error("slice packet too small: {} < {} bytes", dstPacket.size(), totalBytes);
    const SlicePacketHeader hdr{uint32_t(count), e0, e1, e2};
    std::memcpy(dstPacket.data(), &hdr, sizeof(hdr));
    if (count == 0) return totalBytes;
    std::byte* out = dstPacket.data() + sizeof(hdr);
    size_t cursor = 0;
    if constexpr (Rank == 2) {
        for (uint32_t r = 0; r < e0; ++r) {
            const Value* row = &src(box.offset[0] + r, box.offset[1]);
            std::memcpy(out + cursor * sizeof(Value), row, size_t(e1) * sizeof(Value));
            cursor += e1;
        }
    } else {
        for (uint32_t z = 0; z < e0; ++z) {
            for (uint32_t y = 0; y < e1; ++y) {
                const Value* row = &src(box.offset[0] + z, box.offset[1] + y, box.offset[2]);
                std::memcpy(out + cursor * sizeof(Value), row, size_t(e2) * sizeof(Value));
                cursor += e2;
            }
        }
    }
    return totalBytes;
}

/// Распаковывает пакет `SlicePacket<T>` в прямоугольный срез `box` целевого тензора (Rank 2 или 3).
template<class T, size_t Rank>
void unpackSlice(std::span<const std::byte> srcPacket, SliceBox box, Tensor<T, Rank>& dst) {
    using Error = Lattice::Exception<Tensor<T, Rank>>;
    static_assert(Rank == 2 || Rank == 3, "unpackSlice supports 2D and 3D tensors");
    if (srcPacket.size() < sizeof(SlicePacketHeader)) throw Error("slice packet missing header");
    SlicePacketHeader hdr;
    std::memcpy(&hdr, srcPacket.data(), sizeof(hdr));
    const uint32_t e0 = hdr.ext0;
    const uint32_t e1 = hdr.ext1;
    const uint32_t e2 = Rank == 3 ? hdr.ext2 : 1u;
    if constexpr (Rank == 2) {
        if (hdr.ext2 != 1) throw Error("unpackSlice 2D packet expects ext2 == 1 (got {})", hdr.ext2);
    }
    const uint64_t expectedCount = uint64_t(e0) * e1 * e2;
    if (expectedCount != hdr.count)
        throw Error("slice packet header count {} does not match {}x{}x{}", hdr.count, e0, e1, e2);
    const std::array<uint32_t, 3> exts{e0, e1, e2};
    for (size_t d = 0; d < Rank; ++d) {
        if (uint64_t(box.offset[d]) + exts[d] > dst.extent(d))
            throw Error("unpackSlice box axis {} [{}, +{}) exceeds extent {}", d, box.offset[d], exts[d],
                        dst.extent(d));
    }
    const uint64_t payloadBytes = uint64_t(hdr.count) * sizeof(T);
    if (srcPacket.size() < sizeof(hdr) + payloadBytes) throw Error("slice packet payload truncated");
    if (hdr.count == 0) return;
    const std::byte* in = srcPacket.data() + sizeof(hdr);
    size_t cursor = 0;
    if constexpr (Rank == 2) {
        for (uint32_t r = 0; r < e0; ++r) {
            T* row = &dst(box.offset[0] + r, box.offset[1]);
            std::memcpy(row, in + cursor * sizeof(T), size_t(e1) * sizeof(T));
            cursor += e1;
        }
    } else {
        for (uint32_t z = 0; z < e0; ++z) {
            for (uint32_t y = 0; y < e1; ++y) {
                T* row = &dst(box.offset[0] + z, box.offset[1] + y, box.offset[2]);
                std::memcpy(row, in + cursor * sizeof(T), size_t(e2) * sizeof(T));
                cursor += e2;
            }
        }
    }
}

} // namespace Data::Cpu
