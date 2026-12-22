// Lennard-Jones, brute force over fields: rows of a part feel every row of another part
// (or of their own, skipping themselves). One dispatch per other part: each accumulates into
// `force` (`Sum<Force>`, initialized to zero by the runtime).
const WORKGROUP: u32 = 64u;
struct SpaceBox {
    origin: vec3<f32>, _pad0: u32,
    size: vec3<f32>, _pad1: u32,
    inverse: vec3<f32>, _pad2: u32,
    periodic: vec3<u32>, _pad3: u32,
};
struct LennardJones {
    epsilon: f32,
    sigma: f32,
    cutoff: f32,
    _pad: f32,
};
struct PairInfo {
    rows: u32,
    capacity: u32,
    otherRows: u32,
    same: u32,
};
@group(0) @binding(0) var<storage, read> mine: array<f32>;
@group(0) @binding(1) var<storage, read> other: array<f32>;
@group(0) @binding(2) var<storage, read_write> force: array<f32>;
@group(0) @binding(3) var<uniform> box: SpaceBox;
@group(0) @binding(4) var<uniform> potential: LennardJones;
@group(0) @binding(5) var<uniform> info: PairInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= info.rows) { return; }
    let c = info.capacity;
    let mask = vec3<f32>(box.periodic);
    let period = mask * box.size;
    let inverse = mask * box.inverse;
    let at = vec3<f32>(mine[i], mine[c + i], mine[2u * c + i]);
    let cutoff2 = potential.cutoff * potential.cutoff;
    let sigma2 = potential.sigma * potential.sigma;
    var sum = vec3<f32>(0.0);
    for (var j = 0u; j < info.otherRows; j++) {
        if (info.same != 0u && j == i) { continue; }
        var delta = at - vec3<f32>(other[j], other[c + j], other[2u * c + j]);
        delta = delta - period * round(delta * inverse);
        let r2 = dot(delta, delta);
        if (r2 >= cutoff2) { continue; }
        let s2 = sigma2 / r2;
        let s6 = s2 * s2 * s2;
        sum = sum + (24.0 * potential.epsilon * s6 * (2.0 * s6 - 1.0) / r2) * delta;
    }
    force[i] = force[i] + sum.x;
    force[c + i] = force[c + i] + sum.y;
    force[2u * c + i] = force[2u * c + i] + sum.z;
}
