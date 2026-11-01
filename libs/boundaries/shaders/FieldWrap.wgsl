// Positions of mobile rows wrapped into the box along its periodic axes; fixed rows carried
// over. Fields are columns of `capacity` words.
const WORKGROUP: u32 = 64u;
struct Params {
    origin: vec3<f32>, rows: u32,
    size: vec3<f32>, mobile: u32,
    inverse: vec3<f32>, capacity: u32,
    periodic: vec3<u32>, pad: u32,
};
@group(0) @binding(0) var<storage, read> pos: array<f32>;
@group(0) @binding(1) var<storage, read_write> nextPos: array<f32>;
@group(0) @binding(2) var<uniform> params: Params;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= params.rows) { return; }
    for (var axis = 0u; axis < 3u; axis++) {
        let k = axis * params.capacity + i;
        var value = pos[k];
        if (i < params.mobile && params.periodic[axis] != 0u) {
            let o = params.origin[axis];
            let l = params.size[axis];
            var wrapped = (value - o) - l * floor((value - o) * params.inverse[axis]);
            if (wrapped >= l) { wrapped -= l; }
            value = o + wrapped;
        }
        nextPos[k] = value;
    }
}
