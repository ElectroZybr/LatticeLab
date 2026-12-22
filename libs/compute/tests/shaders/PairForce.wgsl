const WORKGROUP: u32 = 64u;

struct PairInfo {
    rows: u32,
    otherRows: u32,
    capacity: u32,
    same: u32,
};

@group(0) @binding(0) var<storage, read>       mine: array<f32>;
@group(0) @binding(1) var<storage, read>       other: array<f32>;
@group(0) @binding(2) var<storage, read_write> force: array<f32>;
@group(0) @binding(3) var<uniform>             info: PairInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= info.rows) { return; }
    let cap = info.capacity;
    let mx = mine[i];
    let my = mine[cap + i];
    let mz = mine[2u * cap + i];
    var fx = 0.0;
    var fy = 0.0;
    var fz = 0.0;
    for (var j = 0u; j < info.otherRows; j++) {
        if (info.same != 0u && i == j) { continue; }
        let dx = mx - other[j];
        let dy = my - other[cap + j];
        let dz = mz - other[2u * cap + j];
        let r2 = dx * dx + dy * dy + dz * dz + 1.0;
        let inv = 1.0 / (r2 * r2);
        fx += dx * inv;
        fy += dy * inv;
        fz += dz * inv;
    }
    force[i] += fx;
    force[cap + i] += fy;
    force[2u * cap + i] += fz;
}
