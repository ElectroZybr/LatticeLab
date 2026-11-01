// KDK, second half: half a kick with the new forces.
const WORKGROUP: u32 = 64u;
struct Params { rows: u32, mobile: u32, capacity: u32, dt: f32 };
@group(0) @binding(0) var<storage, read> vel: array<f32>;
@group(0) @binding(1) var<storage, read> force: array<f32>;
@group(0) @binding(2) var<storage, read> invMass: array<f32>;
@group(0) @binding(3) var<storage, read_write> nextVel: array<f32>;
@group(0) @binding(4) var<uniform> params: Params;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= params.rows) { return; }
    for (var axis = 0u; axis < 3u; axis++) {
        let k = axis * params.capacity + i;
        if (i < params.mobile) {
            nextVel[k] = vel[k] + force[k] * invMass[i] * 0.5 * params.dt;
        } else {
            nextVel[k] = vel[k];
        }
    }
}
