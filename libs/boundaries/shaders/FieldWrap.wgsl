// Positions wrapped in-place into the box along its periodic axes.
const WORKGROUP: u32 = 64u;
struct SpaceBox {
    origin: vec3<f32>, _pad0: u32,
    size: vec3<f32>, _pad1: u32,
    inverse: vec3<f32>, _pad2: u32,
    periodic: vec3<u32>, _pad3: u32,
};
struct PartInfo { rows: u32, capacity: u32 };
@group(0) @binding(0) var<storage, read_write> pos: array<f32>;
@group(0) @binding(1) var<uniform> space: SpaceBox;
@group(0) @binding(2) var<uniform> part: PartInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = id.x + id.y * groups.x * WORKGROUP;
    if (i >= part.rows) { return; }
    for (var axis = 0u; axis < 3u; axis++) {
        if (space.periodic[axis] == 0u) { continue; }
        let k = axis * part.capacity + i;
        let o = space.origin[axis];
        let l = space.size[axis];
        var wrapped = (pos[k] - o) - l * floor((pos[k] - o) * space.inverse[axis]);
        if (wrapped >= l) { wrapped -= l; }
        pos[k] = o + wrapped;
    }
}
