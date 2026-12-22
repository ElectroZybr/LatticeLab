const WORKGROUP: u32 = 64u;
const OP_MIN: u32 = 2u;
struct Info { count: u32, op: u32, pad0: u32, pad1: u32 };
@group(0) @binding(0) var<storage, read>       src: array<f32>;
@group(0) @binding(1) var<storage, read_write> dst: array<f32>;
@group(0) @binding(2) var<uniform>             info: Info;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= info.count) { return; }
    if (info.op == OP_MIN) {
        dst[i] = min(dst[i], src[i]);
    } else {
        dst[i] = max(dst[i], src[i]);
    }
}
