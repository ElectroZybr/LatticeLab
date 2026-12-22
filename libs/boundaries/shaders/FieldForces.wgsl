// Soft walls over fields, after the geometry machine: accumulates the repulsive force layer
// into `force` (`Sum<Force>`).
const WORKGROUP: u32 = 64u;
const LAW_SOFT: u32 = 2u; // Boundaries::Laws::Soft::id

@group(0) @binding(0) var<storage, read> geometryCode: array<Instruction>;
struct Material { law: u32, params: array<f32, 7> };
@group(0) @binding(1) var<storage, read> materials: array<Material>;
@group(0) @binding(2) var<storage, read> pos: array<f32>;
@group(0) @binding(3) var<storage, read_write> force: array<f32>;
struct Params { rows: u32, capacity: u32 };
@group(0) @binding(4) var<uniform> params: Params;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= params.rows) { return; }
    let c = params.capacity;
    let p = vec3<f32>(pos[i], pos[c + i], pos[2u * c + i]);
    let sample = sampleGeometry(p);
    let material = materials[geometryCode[sample.owner].material];
    let depth = material.params[1] - sample.distance;
    if (material.law != LAW_SOFT || depth <= 0.0) { return; }
    let add = material.params[0] * pow(depth, material.params[2] - 1.0) * sample.normal;
    force[i] += add.x; force[c + i] += add.y; force[2u * c + i] += add.z;
}
