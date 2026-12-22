// Универсальная упаковка строк любого поля Data::Table по индексам SendLists в компактный FieldPacket.
const WORKGROUP: u32 = 64u;
const HEADER_WORDS: u32 = 4u;

struct GatherInfo {
    rows: u32,
    colWords: u32,
    srcCapacity: u32,
    indicesOffset: u32,
};

@group(0) @binding(0) var<storage, read>       src: array<u32>;
@group(0) @binding(1) var<storage, read>       indices: array<u32>;
@group(0) @binding(2) var<storage, read_write> packet: array<u32>;
@group(0) @binding(3) var<uniform>             info: GatherInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let k = id.x + id.y * groups.x * WORKGROUP;
    if (k == 0u) {
        packet[0] = info.rows;
        packet[1] = info.colWords;
        packet[2] = 0u;
        packet[3] = 0u;
    }
    if (k >= info.rows) { return; }
    let srcRow = indices[info.indicesOffset + k];
    for (var c = 0u; c < info.colWords; c++) {
        packet[HEADER_WORDS + c * info.rows + k] = src[c * info.srcCapacity + srcRow];
    }
}
