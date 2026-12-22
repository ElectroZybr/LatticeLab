// Hard walls in-place over fields, after the geometry machine (Geometry.wgsl): a particle in a
// hard wall goes back onto the surface and its normal velocity is reflected.
const WORKGROUP: u32 = 64u;
const LAW_HARD: u32 = 1u; // Boundaries::Laws::Hard::id

@group(0) @binding(0) var<storage, read> geometryCode: array<Instruction>;
struct Material { law: u32, params: array<f32, 7> };
@group(0) @binding(1) var<storage, read> materials: array<Material>;
@group(0) @binding(2) var<storage, read_write> pos: array<f32>;
@group(0) @binding(3) var<storage, read_write> vel: array<f32>;
struct Params { rows: u32, capacity: u32, passes: u32, _pad: u32 };
@group(0) @binding(4) var<uniform> params: Params;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= params.rows) { return; }
    let c = params.capacity;
    var p = vec3<f32>(pos[i], pos[c + i], pos[2u * c + i]);
    let sample = sampleGeometry(p);
    if (sample.distance >= 0.0) { return; }
    let material = materials[geometryCode[sample.owner].material];
    if (material.law != LAW_HARD) { return; }
    var current = sample;
    for (var iteration = 0u; iteration < params.passes && current.distance < 0.0; iteration++) {
        p = p - current.normal * current.distance;
        current = sampleGeometry(p);
    }
    var v = vec3<f32>(vel[i], vel[c + i], vel[2u * c + i]);
    let n = current.normal;
    let normalSpeed = dot(v, n);
    if (normalSpeed < 0.0) {
        v = v - (1.0 + material.params[0]) * normalSpeed * n;
    }
    pos[i] = p.x; pos[c + i] = p.y; pos[2u * c + i] = p.z;
    vel[i] = v.x; vel[c + i] = v.y; vel[2u * c + i] = v.z;
}
