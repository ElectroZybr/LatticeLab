const WORKGROUP: u32 = 64u;

struct PartInfo {
    rows: u32,
    capacity: u32,
};

var<workgroup> sharedSum: array<f32, 64>;

@group(0) @binding(0) var<storage, read>       vel: array<f32>;
@group(0) @binding(1) var<storage, read>       invMass: array<f32>;
@group(0) @binding(2) var<storage, read_write> ke: array<f32>;
@group(0) @binding(3) var<uniform>             part: PartInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(local_invocation_id) lid: vec3<u32>) {
    let tid = lid.x;
    let cap = part.capacity;
    var local = 0.0;
    var i = tid;
    while (i < part.rows) {
        let vx = vel[i];
        let vy = vel[cap + i];
        let vz = vel[2u * cap + i];
        let m = 1.0 / invMass[i];
        local += 0.5 * m * (vx * vx + vy * vy + vz * vz);
        i += WORKGROUP;
    }
    sharedSum[tid] = local;
    workgroupBarrier();
    var stride = WORKGROUP / 2u;
    while (stride > 0u) {
        if (tid < stride) {
            sharedSum[tid] += sharedSum[tid + stride];
        }
        workgroupBarrier();
        stride = stride / 2u;
    }
    if (tid == 0u) {
        ke[0] += sharedSum[0];
    }
}
