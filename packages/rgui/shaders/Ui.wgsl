const VERTEX_STRIDE: u32 = 20u;
struct DrawUniform { transform: mat4x4<f32>, translation: vec2<f32>, _pad: vec2<f32> }
@group(0) @binding(0) var<uniform> draw: DrawUniform;
@group(1) @binding(0) var uiTex: texture_2d<f32>;
@group(1) @binding(1) var uiSamp: sampler;
struct VertexIn { @location(0) pos: vec2<f32>, @location(1) color: u32, @location(2) uv: vec2<f32> }
struct VertexOut { @builtin(position) clip: vec4<f32>, @location(0) color: vec4<f32>, @location(1) uv: vec2<f32> }

@vertex fn vs(v: VertexIn) -> VertexOut {
    var o: VertexOut;
    o.clip = draw.transform * vec4<f32>(v.pos + draw.translation, 0.0, 1.0);
    o.color = unpack4x8unorm(v.color);
    o.uv = v.uv;
    return o;
}
@fragment fn fs(i: VertexOut) -> @location(0) vec4<f32> { return textureSample(uiTex, uiSamp, i.uv) * i.color; }
@fragment fn fs_straight(i: VertexOut) -> @location(0) vec4<f32> {
    let s = textureSample(uiTex, uiSamp, i.uv);
    return vec4<f32>(s.rgb * s.a, s.a) * i.color;
}
@fragment fn fs_opaque(i: VertexOut) -> @location(0) vec4<f32> {
    return vec4<f32>(textureSample(uiTex, uiSamp, i.uv).rgb, 1.0) * i.color;
}
@vertex fn vs_fullscreen(@builtin(vertex_index) vid: u32) -> @builtin(position) vec4<f32> {
    return vec4<f32>(f32((vid << 1u) & 2u) * 2.0 - 1.0, 1.0 - f32(vid & 2u) * 2.0, 0.0, 1.0);
}
@fragment fn fs_nop() -> @location(0) vec4<f32> { return vec4<f32>(0.0); }
