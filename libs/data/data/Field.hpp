#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TableAPI.hpp>
#include <lattice-tools/TypeName.hpp>
#include <transfer/Types.hpp>
#include <transfercpu/Storage.hpp>

#include "Color.hpp"

namespace Data {

/// Имя колонки тега: `Tag::name`, иначе имя типа.
template<class Tag>
constexpr std::string_view columnName() {
    if constexpr (requires { Tag::name; })
        return Tag::name;
    else
        return Lattice::typeName<Tag>();
}

struct ColumnSchema {
    std::string name;
    Lattice::TableType type;
    friend bool operator==(const ColumnSchema&, const ColumnSchema&) = default;
};

/// Буфер поля одной части: колонки подряд блоками по `capacity` строк, затем заголовок в 64
/// байтах. Ёмкость кратна 64 строкам: каждый блок начинается с границы 64 байт, размер буфера
/// однозначно даёт ёмкость.
struct FieldSchema {
    struct Header {
        uint32_t rows, capacity, columns, pad;
        uint64_t key, pad1;
    };
    static_assert(sizeof(Header) == 32);

    std::vector<ColumnSchema> columns;
    size_t capacity = 0;

    static constexpr size_t HeaderBytes = 64;
    static size_t round(size_t rows) { return (std::max<size_t>(rows, 1) + 63) / 64 * 64; }

    /// Начало колонки в байтах; при column == columns.size() — начало заголовка.
    uint64_t offset(size_t column) const {
        uint64_t at = 0;
        for (size_t i = 0; i < column; ++i) at += columns[i].type.size * capacity;
        return at;
    }
    uint64_t header() const { return offset(columns.size()); }
    uint64_t bytes() const { return header() + HeaderBytes; }
    /// Одинаковые имена, типы, порядок и ёмкость — одинаковый ключ.
    uint64_t key() const {
        uint64_t hash = 0xcbf29ce484222325;
        const auto mix = [&](uint64_t value) { hash = (hash ^ value) * 0x100000001b3; };
        for (const auto& column : columns) {
            for (char c : column.name) mix(uint8_t(c));
            for (char c : column.type.name) mix(uint8_t(c));
        }
        mix(capacity);
        return hash;
    }
    Transfer::Layout layout() const { return {.bytes = bytes(), .alignment = 64, .schema = key()}; }
    std::optional<size_t> find(std::string_view name) const {
        for (size_t i = 0; i < columns.size(); ++i)
            if (columns[i].name == name) return i;
        return std::nullopt;
    }
};

/// Колонки поля объявляет его тег: `using Columns = std::tuple<…>` — колонки, которые пишутся
/// вместе; тег без Columns — одна колонка, он сам.
template<class Tag>
struct FieldColumns {
    using type = std::tuple<Tag>;
};
template<class Tag>
    requires requires { typename Tag::Columns; }
struct FieldColumns<Tag> {
    using type = typename Tag::Columns;
};

template<class Tag>
struct Field {
    using Columns = typename FieldColumns<Tag>::type;
    static constexpr size_t columns = std::tuple_size_v<Columns>;

    /// Номер колонки в поле.
    template<class Column>
    static constexpr size_t index() {
        return []<class... C>(std::tuple<C...>*) {
            size_t at = 0, found = columns;
            ((std::is_same_v<C, Column> ? found = at : ++at), ...);
            return found;
        }(static_cast<Columns*>(nullptr));
    }
    static FieldSchema schema(size_t capacity) {
        FieldSchema schema{.capacity = FieldSchema::round(capacity)};
        [&]<class... C>(std::tuple<C...>*) {
            (schema.columns.push_back({std::string(columnName<C>()), Lattice::tableType<typename C::type>()}), ...);
        }(static_cast<Columns*>(nullptr));
        return schema;
    }
};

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
        if (rows > capacity())
            throw Lattice::Exception<FieldView>("{} rows in a part of capacity {}", rows, capacity());
    }
    size_t rows() const noexcept { return rows_; }
    size_t capacity() const noexcept { return (bytes_.size() - FieldSchema::HeaderBytes) / rowBytes(); }
    template<class Column>
    auto column() const {
        constexpr auto at = Field<Tag>::template index<Column>();
        static_assert(at < Field<Tag>::columns, "the column is not in this field");
        using T = std::conditional_t<std::is_const_v<Byte>, const typename Column::type, typename Column::type>;
        return std::span<T>{reinterpret_cast<T*>(bytes_.data() + offset<at>() * capacity()), rows_};
    }

private:
    /// Байты всех колонок одной строки.
    static constexpr size_t rowBytes() {
        return []<class... C>(std::tuple<C...>*) {
            return (sizeof(typename C::type) + ...);
        }(static_cast<typename Field<Tag>::Columns*>(nullptr));
    }
    /// Байты строки колонок до `At`-й.
    template<size_t At>
    static constexpr size_t offset() {
        return []<size_t... I>(std::index_sequence<I...>) {
            return (size_t(0) + ... + sizeof(typename std::tuple_element_t<I, typename Field<Tag>::Columns>::type));
        }(std::make_index_sequence<At>());
    }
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

namespace Cpu {
template<class Tag>
FieldView<Tag, const std::byte> read(const Transfer::ReadLease& lease, size_t rows) {
    return {Transfer::Cpu::map(lease), rows};
}
/// Новая версия поля из `rows` строк; заголовок для читателей пишется сразу.
template<class Tag>
FieldView<Tag, std::byte> write(Transfer::WriteLease& lease, size_t rows) {
    const auto bytes = Transfer::Cpu::map(lease);
    const FieldView<Tag, std::byte> view{bytes, rows};
    const auto schema = Field<Tag>::schema(view.capacity());
    ColumnsView<std::byte>{bytes, schema}.setRows(rows);
    return view;
}
inline ColumnsView<const std::byte> columns(const Transfer::ReadLease& lease, const FieldSchema& schema) {
    return {Transfer::Cpu::map(lease), schema};
}
inline ColumnsView<std::byte> columns(Transfer::WriteLease& lease, const FieldSchema& schema) {
    return {Transfer::Cpu::map(lease), schema};
}
}

/// Тип колонки для шейдера: каждый — одно 32-битное слово на строку.
enum class ColumnType : uint32_t { F32 = 1, U32 = 2, I32 = 3, Color = 4 };

/// Тип колонки для шейдера; пусто, если не помещается в слово (текст, 64 бита).
inline std::optional<ColumnType> columnType(Lattice::TableType type) {
    if (type.is<float>()) return ColumnType::F32;
    if (type.is<uint32_t>()) return ColumnType::U32;
    if (type.is<int32_t>()) return ColumnType::I32;
    if (type.is<Color>()) return ColumnType::Color;
    return std::nullopt;
}

}
