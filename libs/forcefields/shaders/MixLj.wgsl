// Precompute Lorentz-Berthelot LJ mixing matrix (dim x dim) from ElementLj lookup table.
const WORKGROUP: u32 = 64u;
struct LjConfig {
    cutoffRatio: f32,
    _pad0: f32,
    _pad1: f32,
    _pad2: f32,
};
struct MixInfo {
    types: u32,
    capacity: u32,
    dim: u32,
    _pad: u32,
};
@group(0) @binding(0) var<storage, read>       elements: array<f32>;
@group(0) @binding(1) var<uniform>             cfg: LjConfig;
@group(0) @binding(2) var<storage, read_write> mix: array<vec4<f32>>;
@group(0) @binding(3) var<uniform>             info: MixInfo;

@compute @workgroup_size(WORKGROUP)
fn main(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let idx = id.x + id.y * groups.x * WORKGROUP;
    let total = info.dim * info.dim;
    if (idx >= total) { return; }
    let i = idx / info.dim;
    let j = idx - i * info.dim;
    if (i >= info.types || j >= info.types || cfg.cutoffRatio <= 0.0) {
        mix[idx] = vec4<f32>(0.0);
        return;
    }
    let c = info.capacity;
    let sA = elements[i];
    let eA = elements[c + i];
    let sB = elements[j];
    let eB = elements[c + j];
    if (sA <= 0.0 || sB <= 0.0 || eA <= 0.0 || eB <= 0.0) {
        mix[idx] = vec4<f32>(0.0);
        return;
    }
    let sigma = 0.5 * (sA + sB);
    let eps = sqrt(eA * eB);
    let cutoff = cfg.cutoffRatio * sigma;
    let sigma2 = sigma * sigma;
    let cutoff2 = cutoff * cutoff;
    let s2 = sigma2 / cutoff2;
    let s6 = s2 * s2 * s2;
    let shift = 4.0 * eps * s6 * (s6 - 1.0);
    mix[idx] = vec4<f32>(sigma2, 24.0 * eps, cutoff2, shift);
}
