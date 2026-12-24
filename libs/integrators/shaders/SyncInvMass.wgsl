// Fill per-atom InvMass from element mass lookup table ElementMass.
const WORKGROUP: u32 = 64u;
struct SyncInfo { rows: u32, types: u32 };
@group(0) @binding(0) var<storage, read>       dataId: array<u32>;
@group(0) @binding(1) var<storage, read>       masses: array<f32>;
@group(0) @binding(2) var<storage, read_write> invMass: array<f32>;
@group(0) @binding(3) var<uniform>             info: SyncInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= info.rows) { return; }
    if (info.types == 0u) {
        invMass[i] = 1.0;
        return;
    }
    let tid = dataId[i];
    var m = 0.0;
    if (tid < info.types) { m = masses[tid]; }
    invMass[i] = select(0.0, 1.0 / m, m > 0.0);
}
