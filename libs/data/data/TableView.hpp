#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <lattice-tools/Exception.hpp>
#include <lattice-tools/TableAPI.hpp>
#include <transfer/Types.hpp>

namespace Data {

/// Номер колонки в таблице и её тип через тег; берётся один раз (add, find), дальше без поиска по имени.
template<class Tag>
struct Column {
    uint8_t index;
};

/// Колонки таблицы и ёмкость в строках; удалённая колонка сохраняет номер, чтобы не сдвигать остальные.
struct TableSchema {
    struct Entry {
        std::string name;
        Lattice::TableType type;
        bool active = true;
    };
    std::vector<Entry> columns;
    size_t capacity = 0;

    /// Буфер: заголовок 64 байта, затем колонки с границы кеш-линии, по capacity строк.
    struct Header {
        uint32_t rows, capacity, columns, pad;
        uint64_t schema;
        uint8_t reserved[40];
    };
    static_assert(sizeof(Header) == 64);

    std::vector<uint64_t> offsets() const {
        std::vector<uint64_t> result(columns.size(), 0);
        uint64_t at = sizeof(Header);
        for (size_t i = 0; i < columns.size(); ++i) {
            if (!columns[i].active) continue;
            at = (at + 63) / 64 * 64;
            result[i] = at;
            at += columns[i].type.size * capacity;
        }
        return result;
    }
    
    uint64_t bytes() const {
        uint64_t end = sizeof(Header);
        const auto at = offsets();
        for (size_t i = 0; i < columns.size(); ++i)
            if (columns[i].active) end = at[i] + columns[i].type.size * capacity;
        return (end + 63) / 64 * 64;
    }

    /// Одинаковые имена, типы, порядок и ёмкость — одинаковый ключ.
    uint64_t key() const {
        uint64_t hash = 0xcbf29ce484222325;
        const auto mix = [&](uint64_t value) { hash = (hash ^ value) * 0x100000001b3; };
        for (const auto& column : columns) {
            for (char c : column.name) mix(uint8_t(c));
            for (char c : column.type.name) mix(uint8_t(c));
            mix(column.active);
        }
        mix(capacity);
        return hash;
    }
    Transfer::Layout layout() const { return {.bytes = bytes(), .alignment = 64, .schema = key()}; }
};

/// Колонки одной версии таблицы: смещения её раскладки, строки из заголовка; ничем не владеет.
template<class Byte>
class TableView {
public:
    size_t rows() const noexcept { return header().rows; }
    template<class Tag>
    auto column(Column<Tag> column) const {
        using T = std::conditional_t<std::is_const_v<Byte>, const typename Tag::type, typename Tag::type>;
        const auto at = offset(column.index);
        return std::span<T>{reinterpret_cast<T*>(bytes_.data() + at), rows()};
    }

protected:
    TableView(std::span<Byte> bytes, std::vector<std::pair<uint8_t, uint64_t>> offsets)
        : bytes_(bytes), offsets_(std::move(offsets)) {}
    const TableSchema::Header& header() const { return *reinterpret_cast<const TableSchema::Header*>(bytes_.data()); }
    uint64_t offset(uint8_t index) const {
        for (const auto& [column, at] : offsets_)
            if (column == index) return at;
        throw Lattice::Exception<TableView>("column {} is not in this version", index);
    }
    std::span<Byte> bytes_;
    std::vector<std::pair<uint8_t, uint64_t>> offsets_;
};
}
