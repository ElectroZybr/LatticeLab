// Универсальная распаковка компактного FieldPacket в хвост [writeAt .. writeAt + rows) поля Data::Table.
const WORKGROUP: u32 = 64u;
const HEADER_WORDS: u32 = 4u;

struct AppendInfo {
    rows: u32,
    colWords: u32,
    dstCapacity: u32,
    writeAt: u32,
};

@group(0) @binding(0) var<storage, read>       packet: array<u32>;
@group(0) @binding(1) var<storage, read_write> dst: array<u32>;
@group(0) @binding(2) var<uniform>             info: AppendInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let k = id.x + id.y * groups.x * WORKGROUP;
    if (k >= info.rows) { return; }
    for (var c = 0u; c < info.colWords; c++) {
        dst[c * info.dstCapacity + info.writeAt + k] = packet[HEADER_WORDS + c * info.rows + k];
    }
}
