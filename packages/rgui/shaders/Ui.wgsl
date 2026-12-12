const VERTEX_STRIDE: u32 = 20u;

struct DrawUniform {
    transform: mat4x4<f32>,
    translation: vec2<f32>,
    _pad: vec2<f32>,
}

@group(0) @binding(0) var<uniform> draw: DrawUniform;
@group(1) @binding(0) var uiTex: texture_2d<f32>;
@group(1) @binding(1) var uiSamp: sampler;

struct VertexIn {
    @location(0) pos: vec2<f32>,
    @location(1) color: u32,
    @location(2) uv: vec2<f32>,
}

struct VertexOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) color: vec4<f32>,
    @location(1) uv: vec2<f32>,
}

@vertex
fn vs(v: VertexIn) -> VertexOut {
    var out: VertexOut;
    let p = v.pos + draw.translation;
    out.clip = draw.transform * vec4<f32>(p, 0.0, 1.0);
    out.color = unpack4x8unorm(v.color);
    out.uv = v.uv;
    return out;
}

@fragment
fn fs(in: VertexOut) -> @location(0) vec4<f32> {
    return textureSample(uiTex, uiSamp, in.uv) * in.color;
}
