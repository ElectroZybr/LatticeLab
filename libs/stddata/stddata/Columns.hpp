#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <Lattice/kernel/TableAPI.hpp>
#include <Lattice/tools/Exception.hpp>

#include "Color.hpp"

namespace StdData {

/// Type of a column in a block; every type is one 32-bit word per row.
enum class ColumnType : uint32_t { F32 = 1, U32 = 2, I32 = 3, Color = 4 };

/// The block type of a table column; none when it does not fit a word (text, 64-bit).
inline std::optional<ColumnType> columnType(Lattice::TableType type) {
    if (type.is<float>()) return ColumnType::F32;
    if (type.is<uint32_t>()) return ColumnType::U32;
    if (type.is<int32_t>()) return ColumnType::I32;
    if (type.is<Color>()) return ColumnType::Color;
    return std::nullopt;
}

/// A column of a block as its readers know it before any data: name and type.
struct ColumnInfo {
    std::string name;
    ColumnType type;
    friend bool operator==(const ColumnInfo&, const ColumnInfo&) = default;
};

/// Columns of a table as one buffer, the same for the CPU and the GPU: a header, an entry
/// per column, then the columns one after another, each from a 16-byte boundary. The
/// schema (names and types, in order) is fixed for a source; rows and offsets change.
///
///     Header { rows, count, 0, 0 }
///     Entry  { type, offset in words, 0, 0 } × count
///     column words …
class ColumnsBlock {
public:
    struct Header { uint32_t rows, count, pad0, pad1; };
    struct Entry { uint32_t type, offset, pad0, pad1; };

    /// The columns `names` of `table` (all word-sized columns when empty).
    ColumnsBlock(const Lattice::Table& table, std::span<const std::string_view> names = {}) : table_(table) {
        if (names.empty()) {
            for (size_t i = 0; i < table.columns(); ++i)
                if (const auto type = columnType(table.column(i).type()))
                    columns_.push_back({i, {std::string(table.column(i).name()), *type}});
            return;
        }
        for (const auto name : names) {
            const auto index = find(table, name);
            const auto type = columnType(table.column(index).type());
            if (!type) throw Lattice::Exception<ColumnsBlock>("column '{}' is not a 32-bit number or color", name);
            columns_.push_back({index, {std::string(name), *type}});
        }
    }

    std::vector<ColumnInfo> schema() const {
        std::vector<ColumnInfo> result;
        for (const auto& column : columns_) result.push_back(column.info);
        return result;
    }

    /// Key of the schema for Transfer::Layout: the same names and types give the same key.
    uint64_t schemaKey() const {
        uint64_t hash = 0xcbf29ce484222325;
        for (const auto& column : columns_) {
            for (char c : column.info.name) hash = (hash ^ uint8_t(c)) * 0x100000001b3;
            hash = (hash ^ uint32_t(column.info.type)) * 0x100000001b3;
        }
        return hash;
    }

    uint64_t bytes() const { return 4 * offset(columns_.size()); }

    void write(std::span<std::byte> out) const {
        if (out.size() != bytes())
            throw Lattice::Exception<ColumnsBlock>("{} bytes for a block of {}", out.size(), bytes());
        std::memset(out.data(), 0, out.size());
        const Header header{uint32_t(table_.rows()), uint32_t(columns_.size()), 0, 0};
        std::memcpy(out.data(), &header, sizeof(header));
        for (size_t c = 0; c < columns_.size(); ++c) {
            const Entry entry{uint32_t(columns_[c].info.type), uint32_t(offset(c)), 0, 0};
            std::memcpy(out.data() + sizeof(Header) + c * sizeof(Entry), &entry, sizeof(entry));
            const auto view = table_.column(columns_[c].index);
            auto* words = out.data() + 4 * offset(c);
            for (size_t row = 0; row < table_.rows(); ++row) std::memcpy(words + 4 * row, view.element(row), 4);
        }
    }

    /// Index of `name` in `schema`; none when absent.
    static std::optional<uint32_t> find(std::span<const ColumnInfo> schema, std::string_view name) {
        for (size_t i = 0; i < schema.size(); ++i)
            if (schema[i].name == name) return uint32_t(i);
        return std::nullopt;
    }

private:
    struct Column {
        size_t index;
        ColumnInfo info;
    };

    static size_t find(const Lattice::Table& table, std::string_view name) {
        for (size_t i = 0; i < table.columns(); ++i)
            if (table.column(i).name() == name) return i;
        throw Lattice::Exception<ColumnsBlock>("table has no column '{}'", name);
    }

    /// Word offset of column `c` (of the end, for c == count).
    size_t offset(size_t c) const {
        const size_t rows = (table_.rows() + 3) / 4 * 4;
        return (sizeof(Header) + columns_.size() * sizeof(Entry)) / 4 + c * rows;
    }

    const Lattice::Table& table_;
    std::vector<Column> columns_;
};

}
