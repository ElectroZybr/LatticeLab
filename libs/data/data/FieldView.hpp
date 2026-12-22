#pragma once

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>

#include <lattice-tools/Exception.hpp>

#include "Schema.hpp"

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

private:
    std::span<Byte> bytes_;
    size_t rows_;
};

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
