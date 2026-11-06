#include "Attribute.hpp"

#include <algorithm>
#include <optional>

#include <lattice-tools/Exception.hpp>

namespace {

std::string_view typeName(Data::ColumnType type) {
    switch (type) {
    case Data::ColumnType::F32: return "f32";
    case Data::ColumnType::U32: return "u32";
    case Data::ColumnType::I32: return "i32";
    case Data::ColumnType::Color: return "color";
    }
    return "?";
}

std::string names(std::span<const ColumnInfo> columns, Data::ColumnType type, std::string_view prefix) {
    std::string result;
    for (const auto& column : columns)
        if (column.type == type) result += (result.empty() ? "" : ", ") + std::string(prefix) + column.name;
    return result;
}

}

std::vector<ColumnInfo> shaderColumns(const Data::FieldSchema& schema, uint32_t field) {
    std::vector<ColumnInfo> columns;
    for (size_t i = 0; i < schema.columns.size(); ++i)
        if (const auto type = Data::columnType(schema.columns[i].type))
            columns.push_back({schema.columns[i].name, *type, i, field});
    return columns;
}

Attribute resolveAttribute(std::string_view spec, const AttributeColumns& columns, Data::ColumnType type) {
    using Error = Lattice::Exception<Attribute>;
    if (spec.empty()) return {};
    constexpr std::string_view tablePrefix = "table.";
    const bool table = spec.starts_with(tablePrefix);
    const auto name = table ? spec.substr(tablePrefix.size()) : spec;
    const auto schema = table ? columns.table : columns.elements;
    const auto found = std::ranges::find(schema, name, &ColumnInfo::name);
    const auto index = found == schema.end() ? std::nullopt : std::optional(uint32_t(found - schema.begin()));
    if (!index || schema[*index].type != type) {
        auto known = names(columns.elements, type, "");
        const auto inTable = names(columns.table, type, tablePrefix);
        if (!inTable.empty()) known += (known.empty() ? "" : ", ") + inTable;
        throw Error("no {} column '{}'; {} columns: [{}]", typeName(type), spec, typeName(type), known);
    }
    return {.source = table ? Attribute::Table : Attribute::Element, .column = *index};
}
