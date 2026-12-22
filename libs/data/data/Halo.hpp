#pragma once

#include <cstdint>
#include <tuple>
#include <utility>

#include "Schema.hpp"

namespace Data {

/// 16-байтный заголовок упакованного пакета строк поля (`FieldPacket<Tag>`).
struct FieldPacketHeader {
    uint32_t rows = 0;
    uint32_t colWords = 0; // число 4-байтных слов в одной строке всех колонок
    uint32_t pad0 = 0;
    uint32_t pad1 = 0;
};
static_assert(sizeof(FieldPacketHeader) == 16);

/// Доменно-независимый пакет упакованных строк любого поля `Data::Field<Tag>`.
/// Каждая колонка выровнена по `alignof(Col::type)`. Для однородных 4-байтных полей раскладка
/// побайтово совпадает с плотной `16 + c * rows * 4` (совместимость с WGSL `GatherRows`/`AppendRows`).
template<class Tag>
struct FieldPacket {
    using FieldTag = Tag;
    static constexpr size_t RowBytes = Field<Tag>::rowBytes();
    static constexpr uint32_t ColWords = uint32_t((RowBytes + 3) / 4);

    static constexpr uint64_t alignUp(uint64_t value, uint64_t alignment) noexcept {
        return (value + alignment - 1) & ~(alignment - 1);
    }

    template<size_t I>
    static constexpr uint64_t columnByteOffset(size_t rows) noexcept {
        static_assert(I < Field<Tag>::columns, "column index out of range");
        uint64_t off = sizeof(FieldPacketHeader);
        if constexpr (I > 0) {
            [&]<size_t... J>(std::index_sequence<J...>) {
                (
                    [&] {
                        using Col = std::tuple_element_t<J, typename Field<Tag>::Columns>;
                        off = alignUp(off, alignof(typename Col::type));
                        off += uint64_t(rows) * sizeof(typename Col::type);
                    }(),
                    ...);
            }(std::make_index_sequence<I>{});
        }
        using Target = std::tuple_element_t<I, typename Field<Tag>::Columns>;
        return alignUp(off, alignof(typename Target::type));
    }

    static constexpr uint64_t endOffset(size_t rows) noexcept {
        uint64_t off = sizeof(FieldPacketHeader);
        [&]<size_t... J>(std::index_sequence<J...>) {
            (
                [&] {
                    using Col = std::tuple_element_t<J, typename Field<Tag>::Columns>;
                    off = alignUp(off, alignof(typename Col::type));
                    off += uint64_t(rows) * sizeof(typename Col::type);
                }(),
                ...);
        }(std::make_index_sequence<Field<Tag>::columns>{});
        return off;
    }

    static constexpr uint64_t packetBytes(size_t rows) noexcept {
        if (rows == 0) return sizeof(FieldPacketHeader);
        return alignUp(endOffset(rows), 4);
    }

    static constexpr size_t maxRowsIn(uint64_t capacityBytes) noexcept {
        if (capacityBytes <= sizeof(FieldPacketHeader)) return 0;
        size_t r = size_t((capacityBytes - sizeof(FieldPacketHeader)) / RowBytes);
        while (r > 0 && packetBytes(r) > capacityBytes) --r;
        return r;
    }
};

/// Описание прямоугольного среза регулярного тензора (до 3 осей).
struct SliceBox {
    uint32_t offset[3]{0, 0, 0};
    uint32_t extent[3]{1, 1, 1};
};

/// 16-байтный заголовок пакета среза регулярного тензора (`SlicePacket<T>`).
struct SlicePacketHeader {
    uint32_t count = 0;
    uint32_t ext0 = 1;
    uint32_t ext1 = 1;
    uint32_t ext2 = 1;
};
static_assert(sizeof(SlicePacketHeader) == 16);

/// Доменно-независимый пакет среза регулярного тензора `Data::Tensor<T, Rank>`.
template<class T>
struct SlicePacket {
    using ValueType = T;

    static constexpr uint64_t packetBytes(size_t count) noexcept {
        const uint64_t raw = sizeof(SlicePacketHeader) + uint64_t(count) * sizeof(T);
        return (raw + 15u) & ~uint64_t{15u};
    }
};

} // namespace Data
