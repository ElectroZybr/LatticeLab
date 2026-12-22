// KDK, second half: half a kick in-place with the new forces.
const WORKGROUP: u32 = 64u;
struct StepParams { dt: f32 };
struct PartInfo   { rows: u32, capacity: u32 };
@group(0) @binding(0) var<storage, read_write> vel: array<f32>;
@group(0) @binding(1) var<storage, read>       force: array<f32>;
@group(0) @binding(2) var<storage, read>       invMass: array<f32>;
@group(0) @binding(3) var<uniform>             step: StepParams;
@group(0) @binding(4) var<uniform>             part: PartInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= part.rows) { return; }
    let scale = 0.5 * step.dt * invMass[i];
    for (var a = 0u; a < 3u; a++) {
        let k = a * part.capacity + i;
        vel[k] = vel[k] + force[k] * scale;
    }
}
