const FILTER_UNIFORM_SIZE: u32 = 128u;
struct FilterUniform { uvRect: vec4<f32>, param0: vec4<f32>, color: vec4<f32>, matrix: mat4x4<f32>, bias: vec4<f32> }
@group(0) @binding(0) var<uniform> fu: FilterUniform;
@group(1) @binding(0) var srcTex: texture_2d<f32>;
@group(1) @binding(1) var srcSamp: sampler;
@group(2) @binding(0) var maskTex: texture_2d<f32>;
@group(2) @binding(1) var maskSamp: sampler;
struct QuadOut { @builtin(position) clip: vec4<f32>, @location(0) uv: vec2<f32> }

@vertex fn vs_quad(@builtin(vertex_index) vid: u32) -> QuadOut {
    let x = f32((vid << 1u) & 2u) * 2.0 - 1.0;
    let y = 1.0 - f32(vid & 2u) * 2.0;
    return QuadOut(vec4<f32>(x, y, 0.0, 1.0), vec2<f32>((x + 1.0) * 0.5, (1.0 - y) * 0.5) * fu.uvRect.zw + fu.uvRect.xy);
}
@fragment fn fs_copy(i: QuadOut) -> @location(0) vec4<f32> { return textureSample(srcTex, srcSamp, i.uv) * fu.param0.x; }
@fragment fn fs_blur(i: QuadOut) -> @location(0) vec4<f32> {
    let r = clamp(i32(fu.param0.z), 0, 24);
    let inv2s2 = -0.5 / pow(max(fu.param0.w, 0.001), 2.0);
    var acc = vec4<f32>(0.0);
    var wsum = 0.0;
    for (var k: i32 = -r; k <= r; k = k + 1) {
        let w = exp(f32(k * k) * inv2s2);
        acc += textureSampleLevel(srcTex, srcSamp, clamp(i.uv + fu.param0.xy * f32(k), fu.bias.xy, fu.bias.zw), 0.0) * w;
        wsum += w;
    }
    return acc / max(wsum, 0.0001);
}
@fragment fn fs_shadow(i: QuadOut) -> @location(0) vec4<f32> {
    let orig = textureSample(srcTex, srcSamp, i.uv);
    let suv = i.uv - fu.param0.xy;
    let inb = step(fu.bias.x, suv.x) * step(suv.x, fu.bias.z) * step(fu.bias.y, suv.y) * step(suv.y, fu.bias.w);
    let sa = textureSample(maskTex, maskSamp, clamp(suv, fu.bias.xy, fu.bias.zw)).a * inb;
    return orig + (fu.color * sa) * (1.0 - orig.a);
}
@fragment fn fs_mask(i: QuadOut) -> @location(0) vec4<f32> {
    return textureSample(srcTex, srcSamp, i.uv) * textureSample(maskTex, maskSamp, i.uv).a;
}
@fragment fn fs_color_matrix(i: QuadOut) -> @location(0) vec4<f32> {
    let s = textureSample(srcTex, srcSamp, i.uv);
    let rgb = select(vec3<f32>(0.0), s.rgb / s.a, s.a > 0.0001);
    let c = clamp(fu.matrix * vec4<f32>(rgb, s.a) + fu.bias, vec4<f32>(0.0), vec4<f32>(1.0));
    return vec4<f32>(c.rgb * c.a, c.a);
}
