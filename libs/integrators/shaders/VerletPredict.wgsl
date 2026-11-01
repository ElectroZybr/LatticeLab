// Verlet, first half: positions from velocities and the forces of the start of the step,
// forces from zero. Fields are columns of `capacity` words; fixed rows are carried over.
const WORKGROUP: u32 = 64u;
struct Params { rows: u32, mobile: u32, capacity: u32, dt: f32 };
@group(0) @binding(0) var<storage, read> pos: array<f32>;
@group(0) @binding(1) var<storage, read> vel: array<f32>;
@group(0) @binding(2) var<storage, read> force: array<f32>;
@group(0) @binding(3) var<storage, read> invMass: array<f32>;
@group(0) @binding(4) var<storage, read_write> nextPos: array<f32>;
@group(0) @binding(5) var<storage, read_write> cleared: array<f32>;
@group(0) @binding(6) var<uniform> params: Params;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= params.rows) { return; }
    for (var axis = 0u; axis < 3u; axis++) {
        let k = axis * params.capacity + i;
        if (i < params.mobile) {
            nextPos[k] = pos[k] + (vel[k] + force[k] * invMass[i] * 0.5 * params.dt) * params.dt;
        } else {
            nextPos[k] = pos[k];
        }
        cleared[k] = 0.0;
    }
}
