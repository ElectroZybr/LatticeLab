// Lennard-Jones, brute force over fields: mobile rows of a part feel every row of another part
// (or of their own, skipping themselves). One dispatch per other part: the first starts from
// the forces before the stage, the next ones add to what the previous wrote.
const WORKGROUP: u32 = 64u;
struct Params {
    period: vec3<f32>, rows: u32,
    inverse: vec3<f32>, mobile: u32,
    capacity: u32, otherRows: u32, same: u32, first: u32,
    epsilon: f32, sigma: f32, cutoff: f32, pad: f32,
};
@group(0) @binding(0) var<storage, read> mine: array<f32>;
@group(0) @binding(1) var<storage, read> other: array<f32>;
@group(0) @binding(2) var<storage, read> force: array<f32>;
@group(0) @binding(3) var<storage, read_write> nextForce: array<f32>;
@group(0) @binding(4) var<uniform> params: Params;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= params.rows) { return; }
    let c = params.capacity;
    var f: vec3<f32>;
    if (params.first != 0u) {
        f = vec3<f32>(force[i], force[c + i], force[2u * c + i]);
    } else {
        f = vec3<f32>(nextForce[i], nextForce[c + i], nextForce[2u * c + i]);
    }
    if (i < params.mobile) {
        let at = vec3<f32>(mine[i], mine[c + i], mine[2u * c + i]);
        let cutoff2 = params.cutoff * params.cutoff;
        let sigma2 = params.sigma * params.sigma;
        var sum = vec3<f32>(0.0);
        for (var j = 0u; j < params.otherRows; j++) {
            if (params.same != 0u && j == i) { continue; }
            var delta = at - vec3<f32>(other[j], other[c + j], other[2u * c + j]);
            delta = delta - params.period * round(delta * params.inverse);
            let r2 = dot(delta, delta);
            if (r2 >= cutoff2) { continue; }
            let s2 = sigma2 / r2;
            let s6 = s2 * s2 * s2;
            sum = sum + (24.0 * params.epsilon * s6 * (2.0 * s6 - 1.0) / r2) * delta;
        }
        f = f + sum;
    }
    nextForce[i] = f.x; nextForce[c + i] = f.y; nextForce[2u * c + i] = f.z;
}
