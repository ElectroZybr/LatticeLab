#include "Attribute.hpp"

#include <Lattice/tools/Exception.hpp>

namespace {

std::string_view typeName(StdData::ColumnType type) {
    switch (type) {
    case StdData::ColumnType::F32: return "f32";
    case StdData::ColumnType::U32: return "u32";
    case StdData::ColumnType::I32: return "i32";
    case StdData::ColumnType::Color: return "color";
    }
    return "?";
}

std::string names(std::span<const StdData::ColumnInfo> columns, StdData::ColumnType type, std::string_view prefix) {
    std::string result;
    for (const auto& column : columns)
        if (column.type == type) result += (result.empty() ? "" : ", ") + std::string(prefix) + column.name;
    return result;
}

}

Attribute resolveAttribute(std::string_view spec, const AttributeColumns& columns, StdData::ColumnType type) {
    using Error = Lattice::Exception<Attribute>;
    if (spec.empty()) return {};
    constexpr std::string_view tablePrefix = "table.";
    const bool table = spec.starts_with(tablePrefix);
    const auto name = table ? spec.substr(tablePrefix.size()) : spec;
    const auto schema = table ? columns.table : columns.elements;
    const auto index = StdData::ColumnsBlock::find(schema, name);
    if (!index || schema[*index].type != type) {
        auto known = names(columns.elements, type, "");
        const auto inTable = names(columns.table, type, tablePrefix);
        if (!inTable.empty()) known += (known.empty() ? "" : ", ") + inTable;
        throw Error("no {} column '{}'; {} columns: [{}]", typeName(type), spec, typeName(type), known);
    }
    return {.source = table ? Attribute::Table : Attribute::Element, .column = *index};
}
