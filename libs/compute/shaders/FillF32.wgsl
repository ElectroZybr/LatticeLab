// Заполнение f32-буфера значением fillBits (используется для инициализации Min/Max-редукций).
const WORKGROUP: u32 = 64u;

struct FillInfo {
    count: u32,
    fillBits: u32,
    _pad0: u32,
    _pad1: u32,
};

@group(0) @binding(0) var<storage, read_write> dst: array<f32>;
@group(0) @binding(1) var<uniform> info: FillInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= info.count) { return; }
    dst[i] = bitcast<f32>(info.fillBits);
}
