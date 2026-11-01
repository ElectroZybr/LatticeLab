// Hard walls over fields, after the geometry machine (Geometry.wgsl): a mobile row in a hard
// wall goes back onto the surface, its normal velocity reflected; other rows are carried over.
const WORKGROUP: u32 = 64u;
const LAW_HARD: u32 = 1u; // Boundaries::Laws::Hard::id

@group(0) @binding(0) var<storage, read> geometryCode: array<Instruction>;
struct Material { law: u32, params: array<f32, 7> };
@group(0) @binding(1) var<storage, read> materials: array<Material>;
@group(0) @binding(2) var<storage, read> pos: array<f32>;
@group(0) @binding(3) var<storage, read> vel: array<f32>;
@group(0) @binding(4) var<storage, read_write> nextPos: array<f32>;
@group(0) @binding(5) var<storage, read_write> nextVel: array<f32>;
struct Params { rows: u32, mobile: u32, capacity: u32, passes: u32 };
@group(0) @binding(6) var<uniform> params: Params;

fn store(i: u32, p: vec3<f32>, v: vec3<f32>) {
    let c = params.capacity;
    nextPos[i] = p.x; nextPos[c + i] = p.y; nextPos[2u * c + i] = p.z;
    nextVel[i] = v.x; nextVel[c + i] = v.y; nextVel[2u * c + i] = v.z;
}

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= params.rows) { return; }
    let c = params.capacity;
    var p = vec3<f32>(pos[i], pos[c + i], pos[2u * c + i]);
    var v = vec3<f32>(vel[i], vel[c + i], vel[2u * c + i]);
    store(i, p, v);
    if (i >= params.mobile) { return; }
    let sample = sampleGeometry(p);
    if (sample.distance >= 0.0) { return; }
    let material = materials[geometryCode[sample.owner].material];
    if (material.law != LAW_HARD) { return; }
    var current = sample;
    for (var iteration = 0u; iteration < params.passes && current.distance < 0.0; iteration++) {
        p = p - current.normal * current.distance;
        current = sampleGeometry(p);
    }
    let n = current.normal;
    let normalSpeed = dot(v, n);
    if (normalSpeed < 0.0) {
        v = v - (1.0 + material.params[0]) * normalSpeed * n;
    }
    store(i, p, v);
}
