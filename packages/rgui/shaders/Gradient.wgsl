const GRADIENT_UNIFORM_SIZE: u32 = 432u;
const MAX_STOPS: u32 = 16u;
struct GradientUniform {
    transform: mat4x4<f32>, translation: vec2<f32>, p0: vec2<f32>, p1: vec2<f32>, _pad: vec2<f32>,
    params: vec4<f32>, colors: array<vec4<f32>, 16>, positions: array<vec4<f32>, 4>,
}
@group(0) @binding(0) var<uniform> grad: GradientUniform;
struct VertexIn { @location(0) pos: vec2<f32>, @location(1) color: u32, @location(2) uv: vec2<f32> }
struct VertexOut { @builtin(position) clip: vec4<f32>, @location(0) color: vec4<f32>, @location(1) uv: vec2<f32> }

@vertex fn vs_grad(v: VertexIn) -> VertexOut {
    return VertexOut(grad.transform * vec4<f32>(v.pos + grad.translation, 0.0, 1.0), unpack4x8unorm(v.color), v.pos);
}
fn stopPos(idx: u32) -> f32 { return grad.positions[idx >> 2u][idx & 3u]; }
fn evalGradient(t_in: f32) -> vec4<f32> {
    let n = u32(clamp(grad.params.y, 1.0, f32(MAX_STOPS)));
    var t = t_in;
    let t0 = stopPos(0u);
    let t1 = stopPos(n - 1u);
    if (grad.params.x > 0.5 && t1 > t0) { t = t0 + fract((t - t0) / (t1 - t0)) * (t1 - t0); }
    if (t <= t0) { return grad.colors[0u]; }
    if (t >= t1) { return grad.colors[n - 1u]; }
    for (var i: u32 = 1u; i < n; i = i + 1u) {
        let p0 = stopPos(i - 1u);
        let p1 = stopPos(i);
        if (t <= p1) { return mix(grad.colors[i - 1u], grad.colors[i], clamp((t - p0) / max(p1 - p0, 0.00001), 0.0, 1.0)); }
    }
    return grad.colors[n - 1u];
}
@fragment fn fs_linear(i: VertexOut) -> @location(0) vec4<f32> {
    return evalGradient(dot(i.uv - grad.p0, grad.p1) / max(dot(grad.p1, grad.p1), 0.00001)) * i.color;
}
@fragment fn fs_radial(i: VertexOut) -> @location(0) vec4<f32> {
    return evalGradient(length((i.uv - grad.p0) / max(grad.p1, vec2<f32>(0.0001)))) * i.color;
}
@fragment fn fs_conic(i: VertexOut) -> @location(0) vec4<f32> {
    let d = i.uv - grad.p0;
    return evalGradient(fract((atan2(d.x, -d.y) - grad.params.z) / 6.28318530718)) * i.color;
}
