const WORKGROUP: u32 = 64u;

struct PartInfo {
    rows: u32,
    capacity: u32,
};

@group(0) @binding(0) var<storage, read>       pos: array<f32>;
@group(0) @binding(1) var<storage, read_write> force: array<f32>;
@group(0) @binding(2) var<uniform>             part: PartInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= part.rows) { return; }
    for (var a = 0u; a < 3u; a++) {
        let k = a * part.capacity + i;
        force[k] += -0.5 * pos[k];
    }
}
