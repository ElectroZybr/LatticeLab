// Lennard-Jones, brute force over fields using precomputed Lorentz-Berthelot mix matrix:
// rows of a part feel every row of another part (or of their own, skipping themselves).
// One dispatch per other part: each accumulates into `force` (`Sum<Force>`, initialized to zero by the runtime).
const WORKGROUP: u32 = 64u;
struct SpaceBox {
    origin: vec3<f32>, _pad0: u32,
    size: vec3<f32>, _pad1: u32,
    inverse: vec3<f32>, _pad2: u32,
    periodic: vec3<u32>, _pad3: u32,
};
struct PairInfo {
    rows: u32,
    capacity: u32,
    otherRows: u32,
    same: u32,
    mixDim: u32,
    _pad0: u32,
    _pad1: u32,
    _pad2: u32,
};
@group(0) @binding(0) var<storage, read> mine: array<f32>;
@group(0) @binding(1) var<storage, read> other: array<f32>;
@group(0) @binding(2) var<storage, read> mineIds: array<u32>;
@group(0) @binding(3) var<storage, read> otherIds: array<u32>;
@group(0) @binding(4) var<storage, read_write> force: array<f32>;
@group(0) @binding(5) var<uniform> box: SpaceBox;
@group(0) @binding(6) var<storage, read> mix: array<vec4<f32>>;
@group(0) @binding(7) var<uniform> info: PairInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= info.rows) { return; }
    let ti = mineIds[i];
    if (ti >= info.mixDim) { return; }
    let c = info.capacity;
    let mask = vec3<f32>(box.periodic);
    let period = mask * box.size;
    let inverse = mask * box.inverse;
    let at = vec3<f32>(mine[i], mine[c + i], mine[2u * c + i]);
    let rowBase = ti * info.mixDim;
    var sum = vec3<f32>(0.0);
    for (var j = 0u; j < info.otherRows; j++) {
        if (info.same != 0u && j == i) { continue; }
        let tj = otherIds[j];
        if (tj >= info.mixDim) { continue; }
        let pair = mix[rowBase + tj];
        var delta = at - vec3<f32>(other[j], other[c + j], other[2u * c + j]);
        delta = delta - period * round(delta * inverse);
        let r2 = dot(delta, delta);
        if (!(r2 < pair.z)) { continue; }
        let s2 = pair.x / r2;
        let s6 = s2 * s2 * s2;
        sum = sum + (pair.y * s6 * (2.0 * s6 - 1.0) / r2) * delta;
    }
    force[i] = force[i] + sum.x;
    force[c + i] = force[c + i] + sum.y;
    force[2u * c + i] = force[2u * c + i] + sum.z;
}
