// Values of elements: group 1, binding 0 — the elements, a version of a table (Data::Table,
// a projection of it): rows in its first word, a column at the word offset its attribute
// carries; binding 2 — the table they index, a block of columns (Data::ColumnsBlock): a
// header (rows, count), an entry per column (type, word offset), then the columns.
// Attribute mirrors Attribute.hpp.
struct Attribute {
    source: u32,            // 0 — none, 1 — a column of the elements, 2 — a column of the table
    column: u32,
    pad0: u32,
    pad1: u32,
};
@group(1) @binding(0) var<storage, read> elements: array<u32>;
@group(1) @binding(2) var<storage, read> table: array<u32>;

fn elementRows() -> u32 { return elements[0]; }
fn elementWord(offset: u32, row: u32) -> u32 { return elements[offset + row]; }
fn tableWord(column: u32, row: u32) -> u32 { return table[table[5u + 4u * column] + row]; }

// The word of `value` for element `row`; `index` picks the row of the table.
fn attributeWord(value: Attribute, index: Attribute, row: u32, missing: u32) -> u32 {
    if (value.source == 1u) {
        return elementWord(value.column, row);
    }
    if (value.source == 2u && table[0] > 0u) {
        var kind = 0u;
        if (index.source == 1u) {
            kind = elementWord(index.column, row) % table[0];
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
