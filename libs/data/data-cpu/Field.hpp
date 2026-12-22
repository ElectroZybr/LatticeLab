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

namespace Data {

/// Колонки поля одной версии по номеру, строки — из заголовка; ничем не владеет, живёт не
/// дольше аренды. Для колонок, известных только во время работы (загрузка, CLI, рендер).
template<class Byte>
class ColumnsView {
public:
    ColumnsView(std::span<Byte> bytes, const FieldSchema& schema) : bytes_(bytes), schema_(&schema) {
        if (bytes.size() < schema.bytes())
            throw Lattice::Exception<ColumnsView>("{} bytes for a field of {}", bytes.size(), schema.bytes());
    }
    const FieldSchema& schema() const noexcept { return *schema_; }
    size_t rows() const { return header().rows; }
    std::conditional_t<std::is_const_v<Byte>, const void*, void*> element(size_t column, size_t row) const {
        return bytes_.data() + schema_->offset(column) + row * schema_->columns.at(column).type.size;
    }
    template<class T>
    std::span<std::conditional_t<std::is_const_v<Byte>, const T, T>> column(size_t index) const {
        if (!schema_->columns.at(index).type.template is<T>())
            throw Lattice::Exception<ColumnsView>("column '{}' is not '{}'", schema_->columns[index].name,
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
            throw Lattice::Exception<ColumnsView>("{} rows in a field of capacity {}", rows, schema_->capacity);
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

/// Колонки поля одной версии по тегам; ничем не владеет, живёт не дольше аренды.
template<class Tag, class Byte>
class FieldView {
public:
    FieldView(std::span<Byte> bytes, size_t rows) : bytes_(bytes), rows_(rows) {
        if (bytes.size() < FieldSchema::HeaderBytes)
            throw Lattice::Exception<FieldView>("{} bytes too small for a field header", bytes.size());
        const size_t dataBytes = bytes.size() - FieldSchema::HeaderBytes;
        constexpr size_t rowSize = Field<Tag>::rowBytes();
        if (dataBytes % rowSize != 0)
            throw Lattice::Exception<FieldView>("{} data bytes not divisible by row size {}", dataBytes, rowSize);
        const size_t cap = dataBytes / rowSize;
        if (cap == 0 || cap % 64 != 0)
            throw Lattice::Exception<FieldView>("field capacity {} must be a nonzero multiple of 64", cap);
        if (rows > cap) throw Lattice::Exception<FieldView>("{} rows in a part of capacity {}", rows, cap);
    }
    static constexpr size_t ColumnCount = Field<Tag>::columns;
    size_t rows() const noexcept { return rows_; }
    size_t capacity() const noexcept { return (bytes_.size() - FieldSchema::HeaderBytes) / Field<Tag>::rowBytes(); }
    template<class Column>
    auto column() const {
        constexpr auto at = Field<Tag>::template index<Column>();
        static_assert(at < Field<Tag>::columns, "the column is not in this field");
        using T = std::conditional_t<std::is_const_v<Byte>, const typename Column::type, typename Column::type>;
        return std::span<T>{reinterpret_cast<T*>(bytes_.data() + Field<Tag>::template rowOffset<at>() * capacity()),
                            rows_};
    }
    /// Compile-time индекс колонки для любых полей (включая разнородные).
    template<size_t I>
    auto column() const {
        static_assert(I < Field<Tag>::columns, "column index out of range");
        using Col = std::tuple_element_t<I, typename Field<Tag>::Columns>;
        using T = std::conditional_t<std::is_const_v<Byte>, const typename Col::type, typename Col::type>;
        return std::span<T>{reinterpret_cast<T*>(bytes_.data() + Field<Tag>::template rowOffset<I>() * capacity()),
                            rows_};
    }
    /// Скалярное поле из одной колонки.
    auto column() const
        requires(Field<Tag>::columns == 1)
    {
        return column<0>();
    }
    /// Индексный доступ по осям/компонентам для однородных полей.
    auto column(size_t index) const
        requires Field<Tag>::uniform
    {
        if (index >= Field<Tag>::columns)
            throw Lattice::Exception<FieldView>("column index {} out of range ({})", index, Field<Tag>::columns);
        using T = std::conditional_t<std::is_const_v<Byte>, const typename Field<Tag>::ValueType,
                                     typename Field<Tag>::ValueType>;
        return std::span<T>{reinterpret_cast<T*>(bytes_.data()) + index * capacity(), rows_};
    }
    /// Все колонки сразу: `std::array` для однородных полей, `std::tuple` для разнородных.
    auto columns() const {
        if constexpr (Field<Tag>::uniform) {
            return [this]<size_t... I>(std::index_sequence<I...>) {
                return std::array{column<I>()...};
            }(std::make_index_sequence<Field<Tag>::columns>{});
        } else {
            return [this]<size_t... I>(std::index_sequence<I...>) {
                return std::tuple{column<I>()...};
            }(std::make_index_sequence<Field<Tag>::columns>{});
        }
    }

private:
    std::span<Byte> bytes_;
    size_t rows_;
};

namespace Cpu {

/// CPU-представление поля части для ядер `Compute`: честная `const`-корректность (`const Field<Tag>&`
/// отдаёт `std::span<const T>`, не-`const` `Field<Tag>&` / `Write<Field<Tag>>` — `std::span<T>`).
template<class Tag>
class Field {
public:
    static constexpr size_t ColumnCount = Data::Field<Tag>::columns;

    Field(std::byte* data, size_t byteSize, PartMeta meta) : data_(data), capacity_(0), meta_(meta) {
        if (byteSize < FieldSchema::HeaderBytes)
            throw Lattice::Exception<Field>("{} bytes too small for a field header", byteSize);
        const size_t dataBytes = byteSize - FieldSchema::HeaderBytes;
        constexpr size_t rowSize = Data::Field<Tag>::rowBytes();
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

    size_t rows() const noexcept { return meta_.owned; }
    size_t ownedRows() const noexcept { return meta_.owned; }
    size_t totalRows() const noexcept { return meta_.total; }
    size_t capacity() const noexcept { return capacity_; }
    PartMeta meta() const noexcept { return meta_; }
    void setMeta(PartMeta meta) {
        if (meta.total > capacity_ || meta.owned > meta.total)
            throw Lattice::Exception<Field>("invalid part meta ({}/{}) for capacity {}", meta.owned, meta.total,
                                            capacity_);
        meta_ = meta;
    }

    template<class Column>
    auto column() {
        return makeColumn<Column, false>();
    }
    template<class Column>
    auto column() const {
        return makeColumn<Column, true>();
    }
    template<size_t I>
    auto column() {
        return makeIndexColumn<I, false>();
    }
    template<size_t I>
    auto column() const {
        return makeIndexColumn<I, true>();
    }
    auto column()
        requires(Data::Field<Tag>::columns == 1)
    {
        return column<0>();
    }
    auto column() const
        requires(Data::Field<Tag>::columns == 1)
    {
        return column<0>();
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
    auto columns() { return makeColumns<false>(); }
    auto columns() const { return makeColumns<true>(); }

private:
    template<class Column, bool IsConst>
    auto makeColumn() const {
        constexpr auto at = Data::Field<Tag>::template index<Column>();
        static_assert(at < Data::Field<Tag>::columns, "the column is not in this field");
        using T = std::conditional_t<IsConst, const typename Column::type, typename Column::type>;
        return std::span<T>{reinterpret_cast<T*>(data_ + Data::Field<Tag>::template rowOffset<at>() * capacity_),
                            meta_.total};
    }
    template<size_t I, bool IsConst>
    auto makeIndexColumn() const {
        static_assert(I < Data::Field<Tag>::columns, "column index out of range");
        using Col = std::tuple_element_t<I, typename Data::Field<Tag>::Columns>;
        using T = std::conditional_t<IsConst, const typename Col::type, typename Col::type>;
        return std::span<T>{reinterpret_cast<T*>(data_ + Data::Field<Tag>::template rowOffset<I>() * capacity_),
                            meta_.total};
    }
    template<bool IsConst>
    auto makeUniformColumn(size_t index) const {
        if (index >= Data::Field<Tag>::columns)
            throw Lattice::Exception<Field>("column index {} out of range ({})", index, Data::Field<Tag>::columns);
        using T = std::conditional_t<IsConst, const typename Data::Field<Tag>::ValueType,
                                     typename Data::Field<Tag>::ValueType>;
        return std::span<T>{reinterpret_cast<T*>(data_) + index * capacity_, meta_.total};
    }
    template<bool IsConst>
    auto makeColumns() const {
        if constexpr (Data::Field<Tag>::uniform) {
            return [this]<size_t... I>(std::index_sequence<I...>) {
                return std::array{makeIndexColumn<I, IsConst>()...};
            }(std::make_index_sequence<Data::Field<Tag>::columns>{});
        } else {
            return [this]<size_t... I>(std::index_sequence<I...>) {
                return std::tuple{makeIndexColumn<I, IsConst>()...};
            }(std::make_index_sequence<Data::Field<Tag>::columns>{});
        }
    }

    std::byte* data_;
    size_t capacity_;
    PartMeta meta_;
};

} // namespace Cpu

/// Строки [begin, end) прежней версии поля — в новую, все колонки.
template<class Tag>
void carry(const FieldView<Tag, std::byte>& next, const FieldView<Tag, const std::byte>& old, size_t begin,
           size_t end) {
    [&]<class... C>(std::tuple<C...>*) {
        (std::copy(old.template column<C>().begin() + begin, old.template column<C>().begin() + end,
                   next.template column<C>().begin() + begin),
         ...);
    }(static_cast<typename Field<Tag>::Columns*>(nullptr));
}

} // namespace Data
