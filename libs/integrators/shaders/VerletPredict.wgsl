// Verlet, first half: positions from velocities and the forces of the start of the step.
const WORKGROUP: u32 = 64u;
struct StepParams { dt: f32 };
struct PartInfo   { rows: u32, capacity: u32 };
@group(0) @binding(0) var<storage, read>       prevPos: array<f32>;
@group(0) @binding(1) var<storage, read_write> pos: array<f32>;
@group(0) @binding(2) var<storage, read>       vel: array<f32>;
@group(0) @binding(3) var<storage, read>       prevForce: array<f32>;
@group(0) @binding(4) var<storage, read>       invMass: array<f32>;
@group(0) @binding(5) var<uniform>             step: StepParams;
@group(0) @binding(6) var<uniform>             part: PartInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= part.rows) { return; }
    for (var a = 0u; a < 3u; a++) {
        let k = a * part.capacity + i;
        pos[k] = prevPos[k] + (vel[k] + prevForce[k] * invMass[i] * 0.5 * step.dt) * step.dt;
    }
}
