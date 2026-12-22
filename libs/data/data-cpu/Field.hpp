#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>

#include <lattice-tools/Exception.hpp>

#include <data/Schema.hpp>

namespace Data::Cpu {

/// Колонки поля одной версии по номеру, строки — из заголовка; ничем не владеет, живёт не
/// дольше аренды. Для колонок, известных только во время работы (загрузка, CLI, рендер).
template<class Byte>
class Columns {
public:
    Columns(std::span<Byte> bytes, const FieldSchema& schema) : bytes_(bytes), schema_(&schema) {
        if (bytes.size() < schema.bytes())
            throw Lattice::Exception<Columns>("{} bytes for a field of {}", bytes.size(), schema.bytes());
    }
    const FieldSchema& schema() const noexcept { return *schema_; }
    size_t rows() const { return header().rows; }
    std::conditional_t<std::is_const_v<Byte>, const void*, void*> element(size_t column, size_t row) const {
        return bytes_.data() + schema_->offset(column) + row * schema_->columns.at(column).type.size;
    }
    template<class T>
    std::span<std::conditional_t<std::is_const_v<Byte>, const T, T>> column(size_t index) const {
        if (!schema_->columns.at(index).type.template is<T>())
            throw Lattice::Exception<Columns>("column '{}' is not '{}'", schema_->columns[index].name,
                                              Lattice::typeKey<T>());
        return {reinterpret_cast<std::conditional_t<std::is_const_v<Byte>, const T, T>*>(bytes_.data() +
                                                                                         schema_->offset(index)),
                rows()};
    }
    /// Заголовок версии: строки, ёмкость и ключ схемы — для читателей без общего кода.
    void setRows(size_t rows) const
        requires(!std::is_const_v<Byte>)
    {
        if (rows > schema_->capacity)
            throw Lattice::Exception<Columns>("{} rows in a field of capacity {}", rows, schema_->capacity);
        const FieldSchema::Header header{
            uint32_t(rows), uint32_t(schema_->capacity), uint32_t(schema_->columns.size()), 0, schema_->key(), 0};
        std::memcpy(bytes_.data() + schema_->header(), &header, sizeof(header));
    }

private:
    FieldSchema::Header header() const {
        FieldSchema::Header header;
        std::memcpy(&header, bytes_.data() + schema_->header(), sizeof(header));
        return header;
    }
    std::span<Byte> bytes_;
    const FieldSchema* schema_;
};

/// CPU-представление поля части с честной `const`-корректностью: `Field<const Tag>` и
/// `const Field<Tag>&` отдают `std::span<const T>`, не-`const` `Field<Tag>&` — `std::span<T>`.
template<class Tag>
class Field {
    using RawTag = std::remove_const_t<Tag>;
    static constexpr bool ReadOnly = std::is_const_v<Tag>;
    using Byte = std::conditional_t<ReadOnly, const std::byte, std::byte>;
    using Schema = Data::Field<RawTag>;

public:
    using Resource = RawTag;
    using ReduceValue = std::conditional_t<Schema::uniform, typename Schema::ValueType, void>;
    static constexpr size_t ColumnCount = Schema::columns;

    Field(Byte* data, size_t byteSize, PartMeta meta) : data_(data), capacity_(0), meta_(meta) {
        if (byteSize < FieldSchema::HeaderBytes)
            throw Lattice::Exception<Field>("{} bytes too small for a field header", byteSize);
        const size_t dataBytes = byteSize - FieldSchema::HeaderBytes;
        constexpr size_t rowSize = Schema::rowBytes();
        if (dataBytes % rowSize != 0)
            throw Lattice::Exception<Field>("{} data bytes not divisible by row size {}", dataBytes, rowSize);
        capacity_ = dataBytes / rowSize;
        if (capacity_ == 0 || capacity_ % 64 != 0)
            throw Lattice::Exception<Field>("field capacity {} must be a nonzero multiple of 64", capacity_);
        if (meta_.total > capacity_)
            throw Lattice::Exception<Field>("{} total rows in a part of capacity {}", meta_.total, capacity_);
        if (meta_.owned > meta_.total)
            throw Lattice::Exception<Field>("{} owned rows exceed {} total rows", meta_.owned, meta_.total);
    }

    Field(std::span<Byte> bytes, PartMeta meta) : Field(bytes.data(), bytes.size(), meta) {}

    Field(std::span<Byte> bytes, size_t rows) : Field(bytes.data(), bytes.size(), PartMeta{0, 0}) {
        if (rows > capacity_) throw Lattice::Exception<Field>("{} rows in a part of capacity {}", rows, capacity_);
        meta_ = {uint32_t(rows), uint32_t(rows)};
    }

    size_t rows() const noexcept { return meta_.owned; }
    size_t ownedRows() const noexcept { return meta_.owned; }
    size_t totalRows() const noexcept { return meta_.total; }
    size_t capacity() const noexcept { return capacity_; }
    PartMeta meta() const noexcept { return meta_; }

    void setMeta(PartMeta meta)
        requires(!ReadOnly)
    {
        if (meta.total > capacity_ || meta.owned > meta.total)
            throw Lattice::Exception<Field>("invalid part meta ({}/{}) for capacity {}", meta.owned, meta.total,
                                            capacity_);
        meta_ = meta;
    }
    void setTotalRows(size_t total)
        requires(!ReadOnly)
    {
        if (total > capacity_)
            throw Lattice::Exception<Field>("invalid total rows {} for capacity {}", total, capacity_);
        setMeta({meta_.owned, uint32_t(total)});
    }

    template<class Column>
    auto column()
        requires(!ReadOnly)
    {
        return makeColumn<Column, false>();
    }
    template<class Column>
    auto column() const {
        return makeColumn<Column, true>();
    }
    template<size_t I>
    auto column()
        requires(!ReadOnly)
    {
        return makeIndexColumn<I, false>();
    }
    template<size_t I>
    auto column() const {
        return makeIndexColumn<I, true>();
    }
    auto column()
        requires(!ReadOnly && Schema::columns == 1)
    {
        return column<0>();
    }
    auto column() const
        requires(Schema::columns == 1)
    {
        return column<0>();
    }
    auto column(size_t index)
        requires(!ReadOnly && Schema::uniform)
    {
        return makeUniformColumn<false>(index);
    }
    auto column(size_t index) const
        requires Schema::uniform
    {
        return makeUniformColumn<true>(index);
    }
    auto columns()
        requires(!ReadOnly)
    {
        return makeColumns<false>();
    }
    auto columns() const { return makeColumns<true>(); }

private:
    template<class Column, bool IsConst>
    auto makeColumn() const {
        constexpr auto at = Schema::template index<Column>();
        static_assert(at < Schema::columns, "the column is not in this field");
        using T = std::conditional_t<IsConst, const typename Column::type, typename Column::type>;
        using OutByte = std::conditional_t<IsConst, const std::byte, std::byte>;
        return std::span<T>{
            reinterpret_cast<T*>(static_cast<OutByte*>(data_) + Schema::template rowOffset<at>() * capacity_),
            meta_.total};
    }
    template<size_t I, bool IsConst>
    auto makeIndexColumn() const {
        static_assert(I < Schema::columns, "column index out of range");
        using Col = std::tuple_element_t<I, typename Schema::Columns>;
        using T = std::conditional_t<IsConst, const typename Col::type, typename Col::type>;
        using OutByte = std::conditional_t<IsConst, const std::byte, std::byte>;
        return std::span<T>{
            reinterpret_cast<T*>(static_cast<OutByte*>(data_) + Schema::template rowOffset<I>() * capacity_),
            meta_.total};
    }
    template<bool IsConst>
    auto makeUniformColumn(size_t index) const {
        if (index >= Schema::columns)
            throw Lattice::Exception<Field>("column index {} out of range ({})", index, Schema::columns);
        using T = std::conditional_t<IsConst, const typename Schema::ValueType, typename Schema::ValueType>;
        using OutByte = std::conditional_t<IsConst, const std::byte, std::byte>;
        return std::span<T>{reinterpret_cast<T*>(static_cast<OutByte*>(data_)) + index * capacity_, meta_.total};
    }
    template<bool IsConst>
    auto makeColumns() const {
        if constexpr (Schema::uniform) {
            return [this]<size_t... I>(std::index_sequence<I...>) {
                return std::array{makeIndexColumn<I, IsConst>()...};
            }(std::make_index_sequence<Schema::columns>{});
        } else {
            return [this]<size_t... I>(std::index_sequence<I...>) {
                return std::tuple{makeIndexColumn<I, IsConst>()...};
            }(std::make_index_sequence<Schema::columns>{});
        }
    }

    Byte* data_;
    size_t capacity_;
    PartMeta meta_;
};

/// Строки [begin, end) прежней версии поля — в новую, все колонки.
template<class Tag, class OldTag>
    requires(!std::is_const_v<Tag> && std::is_same_v<std::remove_const_t<OldTag>, Tag>)
void carry(Field<Tag>& next, const Field<OldTag>& old, size_t begin, size_t end) {
    [&]<class... C>(std::tuple<C...>*) {
        (std::copy(old.template column<C>().begin() + begin, old.template column<C>().begin() + end,
                   next.template column<C>().begin() + begin),
         ...);
    }(static_cast<typename Data::Field<Tag>::Columns*>(nullptr));
}

} // namespace Data::Cpu
