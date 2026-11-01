// Soft walls over fields, after the geometry machine: the force of the layer at a surface is
// added to the forces of mobile rows; other rows are carried over.
const WORKGROUP: u32 = 64u;
const LAW_SOFT: u32 = 2u; // Boundaries::Laws::Soft::id

@group(0) @binding(0) var<storage, read> geometryCode: array<Instruction>;
struct Material { law: u32, params: array<f32, 7> };
@group(0) @binding(1) var<storage, read> materials: array<Material>;
@group(0) @binding(2) var<storage, read> pos: array<f32>;
@group(0) @binding(3) var<storage, read> force: array<f32>;
@group(0) @binding(4) var<storage, read_write> nextForce: array<f32>;
struct Params { rows: u32, mobile: u32, capacity: u32, pad0: u32, forceRange: f32, pad1: f32, pad2: f32, pad3: f32 };
@group(0) @binding(5) var<uniform> params: Params;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= params.rows) { return; }
    let c = params.capacity;
    var f = vec3<f32>(force[i], force[c + i], force[2u * c + i]);
    if (i < params.mobile) {
        let p = vec3<f32>(pos[i], pos[c + i], pos[2u * c + i]);
        let sample = sampleGeometry(p);
        if (sample.distance < params.forceRange) {
            let material = materials[geometryCode[sample.owner].material];
            let depth = material.params[1] - sample.distance;
            if (material.law == LAW_SOFT && depth > 0.0) {
                f = f + material.params[0] * pow(depth, material.params[2] - 1.0) * sample.normal;
            }
        }
    }
    nextForce[i] = f.x; nextForce[c + i] = f.y; nextForce[2u * c + i] = f.z;
}
