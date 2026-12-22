#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <tuple>
#include <type_traits>
#include <vector>

#include <data/Halo.hpp>
#include <data/SendLists.hpp>
#include <lattice-tools/Exception.hpp>
#include <transfer/Domain.hpp>
#include <transfer-cpu/Storage.hpp>

#include "Field.hpp"

namespace Data::Cpu {

/// Невладеющий CPU-вид списков отправки `Data::SendLists` одной части.
class SendLists {
public:
    using Resource = Data::SendLists;
    SendLists() = default;
    SendLists(const uint32_t* data, size_t maxIndices, std::span<const SendEdgeSlice> slices)
        : data_(data), maxIndices_(maxIndices), slices_(slices) {}

    size_t edges() const noexcept { return slices_.size(); }
    SendEdgeSlice slice(size_t edgeIdx) const {
        if (edgeIdx >= slices_.size())
            throw Lattice::Exception<SendLists>("edge index {} out of range ({})", edgeIdx, slices_.size());
        return slices_[edgeIdx];
    }
    std::span<const uint32_t> indices(size_t edgeIdx) const {
        const auto s = slice(edgeIdx);
        return {data_ + s.offset, s.count};
    }

private:
    const uint32_t* data_ = nullptr;
    size_t maxIndices_ = 0;
    std::span<const SendEdgeSlice> slices_;
};

/// Упаковывает списки индексов по исходящим рёбрам части `part` и публикует версию в `host`.
inline void writeSendLists(Data::SendLists& lists, size_t part, Transfer::DomainAPI& host,
                           std::span<const std::vector<uint32_t>> perEdgeIndices) {
    std::vector<SendEdgeSlice> slices;
    slices.reserve(perEdgeIndices.size());
    uint64_t total = 0;
    for (const auto& edgeIdx : perEdgeIndices) {
        if (total > lists.maxIndices() || edgeIdx.size() > lists.maxIndices() - total)
            throw Lattice::Exception<Data::SendLists>("total send indices exceed maxIndices {}", lists.maxIndices());
        slices.push_back({uint32_t(total), uint32_t(edgeIdx.size())});
        total += edgeIdx.size();
    }

    auto write = lists.buffer().part(part).write(host);
    if (!write) throw Lattice::Exception<Data::SendLists>("no free buffer to write SendLists for part {}", part);
    auto bytes = Transfer::Cpu::map(*write);
    auto* dst = reinterpret_cast<uint32_t*>(bytes.data());
    uint64_t cursor = 0;
    for (const auto& edgeIdx : perEdgeIndices) {
        if (!edgeIdx.empty()) std::memcpy(dst + cursor, edgeIdx.data(), edgeIdx.size() * sizeof(uint32_t));
        cursor += edgeIdx.size();
    }
    lists.buffer().part(part).publish(std::move(*write));
    lists.buffer().setMeta(part, {.owned = uint32_t(total), .total = uint32_t(total)});
    lists.setSlices(part, std::move(slices));
}

/// Невладеющий CPU-вид упакованного пакета строк поля `Data::FieldPacket<Tag>`.
/// Компактная раскладка: `FieldPacketHeader` (16 B), затем колонки с выравниванием `alignof(Col::type)`.
template<class Tag>
class FieldPacket {
public:
    using FieldTag = Tag;
    static constexpr size_t ColumnCount = Data::Field<Tag>::columns;

    FieldPacket() = default;
    using Resource = Data::FieldPacket<Tag>;
    FieldPacket(std::byte* data, size_t capacityBytes, uint64_t* actualBytes = nullptr)
        : data_(data), capacityBytes_(capacityBytes), maxRows_(Data::FieldPacket<Tag>::maxRowsIn(capacityBytes)),
          actualBytes_(actualBytes) {}

    size_t maxRows() const noexcept { return maxRows_; }
    size_t rows() const {
        if (actualBytes_ && *actualBytes_ == 0) return 0;
        if (!data_ || capacityBytes_ < sizeof(FieldPacketHeader)) return 0;
        FieldPacketHeader hdr;
        std::memcpy(&hdr, data_, sizeof(hdr));
        if (hdr.rows > maxRows_)
            throw Lattice::Exception<FieldPacket>("packet header rows {} exceed maxRows {}", hdr.rows, maxRows_);
        return hdr.rows;
    }

    FieldPacket& resize(size_t rows) {
        if (rows > maxRows_) throw Lattice::Exception<FieldPacket>("{} packet rows exceed capacity {}", rows, maxRows_);
        const FieldPacketHeader hdr{uint32_t(rows), Data::FieldPacket<Tag>::ColWords, 0, 0};
        std::memcpy(data_, &hdr, sizeof(hdr));
        if (actualBytes_) *actualBytes_ = Data::FieldPacket<Tag>::packetBytes(rows);
        return *this;
    }

    template<size_t I>
    auto column() {
        return makeIndexColumn<I, false>();
    }
    template<size_t I>
    auto column() const {
        return makeIndexColumn<I, true>();
    }
    auto column(size_t index)
        requires Data::Field<Tag>::uniform
    {
        return makeUniformColumn<false>(index);
    }
    auto column(size_t index) const
        requires Data::Field<Tag>::uniform
    {
        return makeUniformColumn<true>(index);
    }

    std::byte* payload() noexcept { return data_ + sizeof(FieldPacketHeader); }
    const std::byte* payload() const noexcept { return data_ + sizeof(FieldPacketHeader); }

private:
    template<size_t I, bool IsConst>
    auto makeIndexColumn() const {
        static_assert(I < ColumnCount, "column index out of range");
        using Col = std::tuple_element_t<I, typename Data::Field<Tag>::Columns>;
        using T = std::conditional_t<IsConst, const typename Col::type, typename Col::type>;
        const size_t n = rows();
        return std::span<T>{reinterpret_cast<T*>(data_ + Data::FieldPacket<Tag>::template columnByteOffset<I>(n)), n};
    }
    template<bool IsConst>
    auto makeUniformColumn(size_t index) const {
        if (index >= ColumnCount)
            throw Lattice::Exception<FieldPacket>("column index {} out of range ({})", index, ColumnCount);
        using T = std::conditional_t<IsConst, const typename Data::Field<Tag>::ValueType,
                                     typename Data::Field<Tag>::ValueType>;
        const size_t n = rows();
        return std::span<T>{reinterpret_cast<T*>(data_ + sizeof(FieldPacketHeader)) + index * n, n};
    }

    std::byte* data_ = nullptr;
    size_t capacityBytes_ = 0;
    size_t maxRows_ = 0;
    uint64_t* actualBytes_ = nullptr;
};

/// Доменно-независимая выборка строк `indices` из любого поля `Data::Cpu::Field<Tag>` в `FieldPacket<Tag>`.
template<class Tag>
void gatherRows(const Field<Tag>& src, std::span<const uint32_t> indices, FieldPacket<std::remove_const_t<Tag>>& dst) {
    using RawTag = std::remove_const_t<Tag>;
    const size_t srcRows = src.totalRows();
    for (uint32_t idx : indices) {
        if (idx >= srcRows)
            throw Lattice::Exception<Field<RawTag>>("gatherRows index {} out of range ({})", idx, srcRows);
    }
    const size_t n = indices.size();
    dst.resize(n);
    if (n == 0) return;
    [&]<size_t... I>(std::index_sequence<I...>) {
        (
            [&] {
                const auto sCol = src.template column<I>();
                auto dCol = dst.template column<I>();
                for (size_t k = 0; k < n; ++k) dCol[k] = sCol[indices[k]];
            }(),
            ...);
    }(std::make_index_sequence<Data::Field<RawTag>::columns>{});
}

/// Доменно-независимое дописывание строк из `FieldPacket<Tag>` в хвост `Data::Cpu::Field<Tag>` начиная с `writeAt`.
template<class Tag>
void appendRows(const FieldPacket<Tag>& src, Field<Tag>& dst, size_t writeAt) {
    const size_t n = src.rows();
    if (n == 0) return;
    if (writeAt + n > dst.capacity())
        throw Lattice::Exception<Field<Tag>>("appendRows [{}, +{}) exceeds capacity {}", writeAt, n, dst.capacity());
    if (writeAt + n > dst.totalRows()) dst.setTotalRows(writeAt + n);
    [&]<size_t... I>(std::index_sequence<I...>) {
        (
            [&] {
                const auto sCol = src.template column<I>();
                auto dCol = dst.template column<I>();
                std::memcpy(dCol.data() + writeAt, sCol.data(), sCol.size_bytes());
            }(),
            ...);
    }(std::make_index_sequence<Data::Field<Tag>::columns>{});
}

} // namespace Data::Cpu
