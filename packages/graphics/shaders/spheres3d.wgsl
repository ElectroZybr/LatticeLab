// Spheres of elements: one row — one sphere. Center, radius and color are attributes
// (Attributes.wgsl), the surface is the object's material lit by the lighting model; both
// texts come before this one. The color of an element tints the material's.
struct Camera {
    viewProjection: mat4x4<f32>,
    view: mat4x4<f32>,
    projection: mat4x4<f32>,
    position: vec4<f32>,
};
// Mirrors SphereLook in SphereRenderer.hpp.
struct Look {
    x: Attribute,
    y: Attribute,
    z: Attribute,
    kind: Attribute,
    radius: Attribute,
    color: Attribute,
    material: Material,
    scale: vec4<f32>,       // x — radius scale
    rows: vec4<u32>,        // words of the rows: x — of the elements, y — of the table
};
@group(0) @binding(0) var<uniform> camera: Camera;
@group(1) @binding(1) var<uniform> look: Look;

struct VSOut {
    @builtin(position) position: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) tint: vec3<f32>,
    @location(2) center: vec3<f32>,
    @location(3) radius: f32,
};

@vertex
fn vs(@builtin(vertex_index) vertex: u32, @builtin(instance_index) row: u32) -> VSOut {
    var out: VSOut;
    // Instances are drawn for whole blocks of four rows; the rest collapse to nothing.
    if (row >= elementRows()) {
        out.position = vec4<f32>(2.0, 2.0, 2.0, 1.0);
        return out;
    }
    var corners = array<vec2<f32>, 6>(
        vec2<f32>(-1.0, -1.0), vec2<f32>(1.0, -1.0), vec2<f32>(1.0, 1.0),
        vec2<f32>(-1.0, -1.0), vec2<f32>(1.0, 1.0), vec2<f32>(-1.0, 1.0)
    );
    let corner = corners[vertex];
    let center = vec3<f32>(attributeF32(look.x, look.kind, row, 0.0),
                           attributeF32(look.y, look.kind, row, 0.0),
                           attributeF32(look.z, look.kind, row, 0.0));
    let radius = attributeF32(look.radius, look.kind, row, 1.0) * look.scale.x;

    let right = vec3<f32>(camera.view[0][0], camera.view[1][0], camera.view[2][0]);
    let up = vec3<f32>(camera.view[0][1], camera.view[1][1], camera.view[2][1]);
    let world = center + (right * corner.x + up * corner.y) * radius;

    out.position = camera.viewProjection * vec4<f32>(world, 1.0);
    out.uv = corner;
    out.tint = look.material.color * attributeColor(look.color, look.kind, row).rgb;
    out.center = center;
    out.radius = radius;
    return out;
}

struct FSOut {
    @builtin(frag_depth) depth: f32,
    @location(0) color: vec4<f32>,
};

@fragment
fn fs(in: VSOut) -> FSOut {
    let d2 = dot(in.uv, in.uv);
    if (d2 > 1.0) {
        discard;
    }
    // The sphere's surface under this pixel: its world point and normal (the camera's axes
    // are the rows of the view matrix), lit by the scene and with its real depth.
    let right = vec3<f32>(camera.view[0][0], camera.view[1][0], camera.view[2][0]);
    let up = vec3<f32>(camera.view[0][1], camera.view[1][1], camera.view[2][1]);
    let back = vec3<f32>(camera.view[0][2], camera.view[1][2], camera.view[2][2]);
    let normal = normalize(right * in.uv.x + up * in.uv.y + back * sqrt(1.0 - d2));
    let surface = in.center + normal * in.radius;
    let clip = camera.viewProjection * vec4<f32>(surface, 1.0);
    var material = look.material;
    material.color = in.tint;

    var out: FSOut;
    out.depth = clip.z / clip.w;
    out.color = vec4<f32>(shade(material, surface, normal, normalize(camera.position.xyz - surface)), 1.0);
    return out;
}
