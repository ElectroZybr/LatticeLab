#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include <stddata/Columns.hpp>

/// Where a value of an element comes from: nothing (the renderer's default), a column of
/// the elements, or a column of the table the elements index. WGSL mirrors it as
/// `Attribute` (shaders/Attributes.wgsl); every renderer reads its values the same way.
struct Attribute {
    enum Source : uint32_t { None = 0, Element = 1, Table = 2 };
    uint32_t source = None;
    uint32_t column = 0;
    uint32_t pad0 = 0, pad1 = 0;
};

static_assert(sizeof(Attribute) == 16);

/// The columns an attribute may name: of the elements and of the table they index.
struct AttributeColumns {
    std::span<const StdData::ColumnInfo> elements;
    std::span<const StdData::ColumnInfo> table;
};

/// `spec`: "" — none, "name" — a column of the elements, "table.name" — a column of the
/// table. Throws a message naming what is there when the column is absent or of another type.
Attribute resolveAttribute(std::string_view spec, const AttributeColumns& columns, StdData::ColumnType type);
