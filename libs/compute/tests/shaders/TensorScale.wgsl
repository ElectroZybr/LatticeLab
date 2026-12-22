const WORKGROUP: u32 = 64u;
struct TensorInfo { count: u32, scale: f32, pad0: u32, pad1: u32 };
@group(0) @binding(0) var<storage, read>       src: array<f32>;
@group(0) @binding(1) var<storage, read_write> dst: array<f32>;
@group(0) @binding(2) var<uniform>             info: TensorInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= info.count) { return; }
    dst[i] = src[i] * info.scale;
}
