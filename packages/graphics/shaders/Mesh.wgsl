// Faces lit by the viewport's lights through the lighting model (or a flat fill), and the
// geometric edges of the shape, drawn as
// screen-space quads. The lighting model (Material, lights, shade) comes before this text.
struct Camera {
    viewProjection: mat4x4<f32>,
    view: mat4x4<f32>,
    projection: mat4x4<f32>,
    position: vec4<f32>,
    viewport: vec4<f32>,
};
struct Vertex {
    position: vec4<f32>,
    normal: vec4<f32>,
};
struct Edge {
    first: vec3<f32>,
    begin: f32,
    second: vec3<f32>,
    end: f32,
    cosine: f32,
    kind: u32,
    pad: vec2<u32>,
};
// Mirrors `Uniform` in ShadedMesh.cpp.
struct Object {
    model: mat4x4<f32>,
    normalMatrix: mat4x4<f32>,
    material: Material,
    fill: vec4<f32>,        // rgb; w: 1 lit faces instead, 0 the flat fill, −1 no surface (only the triangles)
    wire: vec4<f32>,        // triangles: rgb, width (0: off)
    edge: vec4<f32>,        // visible lines: rgb, width
    lines: vec4<f32>,       // cos of the crease angle, dash length, visible/hidden mask, dashed hidden lines
};
const EDGE_MESH: u32 = 0u;
// Parts of the geometric frame drawn by each pass.
const LINES_VISIBLE: u32 = 1u;
const LINES_HIDDEN: u32 = 2u;
@group(0) @binding(0) var<uniform> camera: Camera;
@group(1) @binding(0) var<storage, read> vertices: array<Vertex>;
@group(1) @binding(1) var<storage, read> indices: array<u32>;
@group(1) @binding(2) var<uniform> object: Object;
@group(1) @binding(3) var<storage, read> edges: array<Edge>;

struct FaceOut {
    @builtin(position) position: vec4<f32>,
    @location(0) world: vec3<f32>,
    @location(1) normal: vec3<f32>,
    @location(2) barycentric: vec3<f32>,
};

@vertex
fn vs(@builtin(vertex_index) corner: u32) -> FaceOut {
    let vertex = vertices[indices[corner]];
    let world = object.model * vec4<f32>(vertex.position.xyz, 1.0);
    var barycentric = vec3<f32>(0.0);
    barycentric[corner % 3u] = 1.0;

    let normal = vertex.normal.xyz;

    var out: FaceOut;
    out.position = camera.viewProjection * world;
    out.world = world.xyz;
    out.normal = (object.normalMatrix * vec4<f32>(normal, 0.0)).xyz;
    out.barycentric = barycentric;
    return out;
}

struct SurfaceOut {
    @location(0) color: vec4<f32>,
    @builtin(frag_depth) depth: f32,
};

// A thick line tests a small footprint around its centerline. Allow that footprint's surface depth variation,
// rather than moving the line in world space or misclassifying alternate pixels of its own front-facing surface.
fn surfaceDepth(position: vec4<f32>) -> f32 {
    let slope = abs(dpdx(position.z)) + abs(dpdy(position.z));
    let width = 0.5 * object.edge.w + 1.0;
    let enabled = (u32(object.lines.z) & 3u) != 0u;
    return min(1.0, position.z + select(0.0, 2e-6 + slope * width, enabled));
}

@fragment
fn fs(in: FaceOut, @builtin(front_facing) front: bool) -> SurfaceOut {
    let depth = surfaceDepth(in.position);
    let pixels = in.barycentric / max(fwidth(in.barycentric), vec3<f32>(1e-6));
    let edge = 1.0 - smoothstep(0.0, 1.0, min(pixels.x, min(pixels.y, pixels.z)) - 0.5 * object.wire.w + 0.5);
    let wire = select(0.0, edge, object.wire.w > 0.0);
    if (object.fill.w < 0.0) {
        if (wire <= 0.0) { discard; }
        return SurfaceOut(vec4<f32>(object.wire.rgb, wire), depth);
    }
    var color = object.fill.rgb;
    if (object.fill.w > 0.0) {
        var normal = normalize(in.normal);
        if (!front) { normal = -normal; }
        color = shade(object.material, in.world, normal, normalize(camera.position.xyz - in.world));
    }
    return SurfaceOut(vec4<f32>(mix(color, object.wire.rgb, wire), object.material.opacity), depth);
}

// The depth pass: only depth is written, every fragment of the surface counts.
@fragment
fn fsDepth(in: FaceOut) -> SurfaceOut { return SurfaceOut(vec4<f32>(0.0), surfaceDepth(in.position)); }

struct LineOut {
    @builtin(position) position: vec4<f32>,
    @location(0) along: f32,
    @location(1) @interpolate(linear) across: f32,
};

// Explicit geometric curves; their existence never depends on the camera. Clip the centerline before expansion,
// including a segment crossing the near plane, rather than dropping it when one endpoint is behind the camera.
fn line(index: u32, part: u32) -> LineOut {
    var out: LineOut;
    out.position = vec4<f32>(2.0, 2.0, 2.0, 1.0);
    let edge = edges[index / 6u];
    if (edge.kind == EDGE_MESH && edge.cosine >= object.lines.x) { return out; }
    if ((u32(object.lines.z) & part) == 0u) { return out; }
    var ca = camera.viewProjection * object.model * vec4<f32>(edge.first, 1.0);
    var cb = camera.viewProjection * object.model * vec4<f32>(edge.second, 1.0);
    var begin = edge.begin;
    var end = edge.end;
    if (ca.z < 0.0 && cb.z < 0.0) { return out; }
    if (ca.z < 0.0) {
        let t = ca.z / (ca.z - cb.z);
        ca = mix(ca, cb, t);
        begin = mix(begin, end, t);
    } else if (cb.z < 0.0) {
        let t = cb.z / (cb.z - ca.z);
        cb = mix(cb, ca, t);
        end = mix(end, begin, t);
    }
    if (ca.w <= 1e-6 || cb.w <= 1e-6) { return out; }
    // A small depth-space tolerance, shared by visible and hidden passes. It does not move geometry in world space.
    let bias = 2e-6;
    ca.z = max(0.0, ca.z - bias * ca.w);
    cb.z = max(0.0, cb.z - bias * cb.w);
    let half = 0.5 * camera.viewport.xy;
    let sa = ca.xy / ca.w * half;
    let sb = cb.xy / cb.w * half;
    let span = length(sb - sa);
    let direction = select(vec2<f32>(1.0, 0.0), (sb - sa) / span, span > 1e-6);
    let side = vec2<f32>(-direction.y, direction.x);

    let corners = array<vec2<f32>, 6>(
        vec2<f32>(0.0, -1.0), vec2<f32>(1.0, -1.0), vec2<f32>(1.0, 1.0),
        vec2<f32>(0.0, -1.0), vec2<f32>(1.0, 1.0), vec2<f32>(0.0, 1.0));
    let corner = corners[index % 6u];
    let reach = 0.5 * object.edge.w + 1.0;
    var position = mix(ca, cb, corner.x);
    position = vec4<f32>(position.xy + side * corner.y * reach / half * position.w, position.zw);
    out.position = position;
    // A shared projection scale at the object origin keeps the phase continuous across a whole curve.
    let origin = camera.view * object.model * vec4<f32>(0.0, 0.0, 0.0, 1.0);
    let scale = half.y * abs(camera.projection[1][1]) / max(abs(origin.z), 1e-3);
    out.along = mix(begin, end, corner.x) * scale;
    out.across = corner.y * reach;
    return out;
}

@vertex
fn vsEdge(@builtin(vertex_index) index: u32) -> LineOut { return line(index, LINES_VISIBLE); }

@vertex
fn vsHidden(@builtin(vertex_index) index: u32) -> LineOut { return line(index, LINES_HIDDEN); }

fn coverage(across: f32, width: f32) -> f32 {
    return clamp(0.5 * width + 0.5 - abs(across), 0.0, 1.0);
}

@fragment
fn fsEdge(in: LineOut) -> @location(0) vec4<f32> {
    return vec4<f32>(object.edge.rgb, coverage(in.across, object.edge.w));
}

@fragment
fn fsHidden(in: LineOut) -> @location(0) vec4<f32> {
    if (object.lines.w > 0.0 && object.lines.y > 0.0 && fract(in.along / object.lines.y) > 0.5) { discard; }
    return vec4<f32>(object.edge.rgb, coverage(in.across, object.edge.w));
}
