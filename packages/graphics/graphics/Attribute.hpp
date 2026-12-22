#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <data/Schema.hpp>
#include <lattice-tools/Color.hpp>

/// Тип колонки для шейдера: каждый — одно 32-битное слово на строку.
enum class ColumnType : uint32_t { F32 = 1, U32 = 2, I32 = 3, Color = 4 };

/// Тип колонки для шейдера; пусто, если не помещается в слово (текст, 64 бита).
inline std::optional<ColumnType> columnType(Data::TypeDesc type) noexcept {
    if (type.is<float>()) return ColumnType::F32;
    if (type.is<uint32_t>()) return ColumnType::U32;
    if (type.is<int32_t>()) return ColumnType::I32;
    if (type.is<Lattice::Rgba8>()) return ColumnType::Color;
    return std::nullopt;
}

/// Where a value of an element comes from: nothing (the renderer's default), a column of
/// the elements, or a column of the table the elements index. WGSL mirrors it as
/// `Attribute` (shaders/Attributes.wgsl); every renderer reads its values the same way.
/// `column`: resolved — the position among the columns of AttributeColumns; in a look sent to
/// the GPU — the word offset of the column in the delivered version.
struct Attribute {
    enum Source : uint32_t { None = 0, Element = 1, Table = 2 };
    uint32_t source = None;
    uint32_t column = 0;
    uint32_t field = 0; // a column of the elements: which field of the part
    uint32_t pad = 0;
};

static_assert(sizeof(Attribute) == 16);

/// A column a shader reads: its name, its word type, its number in the field's schema and the
/// field among those of the elements.
struct ColumnInfo {
    std::string name;
    ColumnType type;
    size_t index;
    uint32_t field = 0;
};

/// The 32-bit columns of a field, which a shader can read.
std::vector<ColumnInfo> shaderColumns(const Data::FieldSchema& schema, uint32_t field = 0);

/// The columns an attribute may name: of the elements and of the table they index.
struct AttributeColumns {
    std::span<const ColumnInfo> elements;
    std::span<const ColumnInfo> table;
};

/// `spec`: "" — none, "name" — a column of the elements, "table.name" — a column of the
/// table. Throws a message naming what is there when the column is absent or of another type.
Attribute resolveAttribute(std::string_view spec, const AttributeColumns& columns, ColumnType type);
