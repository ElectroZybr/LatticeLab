// Values of elements: group 1, bindings 0 and 3 — the elements, versions of two fields of a part
// of a table (Data::Table): a column of the field its attribute names at the word offset it
// carries, the rows at the word `look.rows.x` of the first field (the header after the columns);
// binding 2 — the table they index, a version of a field the same way, its rows at
// `look.rows.y`. The including shader declares `look`.
// Attribute mirrors Attribute.hpp.
struct Attribute {
    source: u32,            // 0 — none, 1 — a column of the elements, 2 — a column of the table
    column: u32,            // the word offset of the column in its version
    field: u32,             // a column of the elements: 0 — the first field, 1 — the second
    pad: u32,
};
@group(1) @binding(0) var<storage, read> elements: array<u32>;
@group(1) @binding(2) var<storage, read> table: array<u32>;
@group(1) @binding(3) var<storage, read> second: array<u32>;

fn elementRows() -> u32 { return elements[look.rows.x]; }
fn tableRows() -> u32 { return table[look.rows.y]; }
fn elementWord(value: Attribute, row: u32) -> u32 {
    if (value.field == 1u) {
        return second[value.column + row];
    }
    return elements[value.column + row];
}
fn tableWord(offset: u32, row: u32) -> u32 { return table[offset + row]; }

// The word of `value` for element `row`; `index` picks the row of the table.
fn attributeWord(value: Attribute, index: Attribute, row: u32, missing: u32) -> u32 {
    if (value.source == 1u) {
        return elementWord(value, row);
    }
    if (value.source == 2u && tableRows() > 0u) {
        var kind = 0u;
        if (index.source == 1u) {
            kind = elementWord(index, row) % tableRows();
        }
        return tableWord(value.column, kind);
    }
    return missing;
}

fn attributeF32(value: Attribute, index: Attribute, row: u32, missing: f32) -> f32 {
    return bitcast<f32>(attributeWord(value, index, row, bitcast<u32>(missing)));
}

fn attributeColor(value: Attribute, index: Attribute, row: u32) -> vec4<f32> {
    return unpack4x8unorm(attributeWord(value, index, row, 0xFFFFFFFFu));
}
