// Dual contouring of a geometry program in bricks of 8³ cells; only bricks the surface may
// cross are sampled. Prepended: the geometry machine and `sdfDistance` (generated code).
const BRICK: u32 = 8u;
const BRICK_CELLS: u32 = 512u;
const BRICK_CORNERS: u32 = 729u;
const SLOT_WORDS: u32 = 1241u;           // samples (729 f32), then cell vertices (512 u32)
const NONE: u32 = 0xFFFFFFFFu;
const EDGE_OUTLINE: u32 = 1u;
const EDGE_FACE: u32 = 2u;
const FACE_STEPS: i32 = 6;             // bisection of a quad side for the line between two faces
const FACE_REACH: f32 = 0.05;          // where each face's normal is taken, cells off the line
const FACE_STEP: f32 = 0.005;          // the step of that gradient, a share of the cell
// As in DualContour.hpp.
const REFINE_STEPS: i32 = 2;
const GRADIENT_STEP: f32 = 0.05;
const TRUNCATE: f32 = 0.1;
const REACH: f32 = 0.5;
const JACOBI_SWEEPS: i32 = 5;

struct Params {
    origin: vec4<f32>,      // w: cell size
    bricks: vec4<u32>,      // w: total
    capacity: vec4<u32>,    // slots, vertices, indices, edges
};
struct Counters {
    slots: atomic<u32>,
    vertices: atomic<u32>,
    indices: atomic<u32>,
    edges: atomic<u32>,
};
struct Vertex {
    position: vec4<f32>,
    normal: vec4<f32>,
};
struct Edge {
    a: u32,
    b: u32,
    kind: u32,              // EDGE_OUTLINE: a, b and the normals of their faces; EDGE_FACE: ends in first, second
    pad1: u32,
    first: vec4<f32>,
    second: vec4<f32>,
};

@group(0) @binding(0) var<storage, read> geometryCode: array<Instruction>;
@group(0) @binding(1) var<uniform> params: Params;
@group(0) @binding(2) var<storage, read_write> counters: Counters;
@group(0) @binding(3) var<storage, read_write> slotOf: array<u32>;
@group(0) @binding(4) var<storage, read_write> brickOf: array<u32>;
@group(0) @binding(5) var<storage, read_write> slotData: array<u32>;
@group(0) @binding(6) var<storage, read_write> vertices: array<Vertex>;
@group(0) @binding(7) var<storage, read_write> indices: array<u32>;
@group(0) @binding(8) var<storage, read_write> edges: array<Edge>;

fn gridIndex(id: vec3<u32>, groups: vec3<u32>) -> u32 { return id.x + id.y * groups.x * 64u; }

fn brickCoord(index: u32) -> vec3<u32> {
    let b = params.bricks;
    return vec3<u32>(index % b.x, (index / b.x) % b.y, index / (b.x * b.y));
}

fn cornerPosition(corner: vec3<u32>) -> vec3<f32> {
    return params.origin.xyz + vec3<f32>(corner) * params.origin.w;
}

fn activeSlots() -> u32 {
    return min(atomicLoad(&counters.slots), params.capacity.x);
}

fn sampleAt(slot: u32, local: vec3<u32>) -> f32 {
    return bitcast<f32>(slotData[slot * SLOT_WORDS + (local.z * 9u + local.y) * 9u + local.x]);
}

fn cellVertexAt(slot: u32, cell: u32) -> u32 {
    return slotData[slot * SLOT_WORDS + BRICK_CORNERS + cell];
}

@compute @workgroup_size(64)
fn clear(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = gridIndex(id, groups);
    if (i < params.bricks.w) { slotOf[i] = NONE; }
}

// A brick is kept when the surface may cross it: |d| at its center within the half
// diagonal (the program's distance never overestimates).
@compute @workgroup_size(64)
fn classify(@builtin(global_invocation_id) id: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>) {
    let i = gridIndex(id, groups);
    if (i >= params.bricks.w) { return; }
    let cell = params.origin.w;
    let center = params.origin.xyz + (vec3<f32>(brickCoord(i) * BRICK) + 4.0) * cell;
    if (abs(sdfDistance(center)) > 4.0 * cell * 1.7320508 + cell * 1e-3) { return; }
    let slot = atomicAdd(&counters.slots, 1u);
    if (slot < params.capacity.x) {
        slotOf[i] = slot;
        brickOf[slot] = i;
    }
}

@compute @workgroup_size(64)
fn sample(@builtin(workgroup_id) group: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>,
          @builtin(local_invocation_index) lane: u32) {
    let slot = group.x + group.y * groups.x;
    if (slot >= activeSlots()) { return; }
    let base = brickCoord(brickOf[slot]) * BRICK;
    for (var k = lane; k < BRICK_CORNERS; k += 64u) {
        let local = vec3<u32>(k % 9u, (k / 9u) % 9u, k / 81u);
        slotData[slot * SLOT_WORDS + k] = bitcast<u32>(sdfDistance(cornerPosition(base + local)));
    }
}

const CORNERS = array<vec3<u32>, 8>(
    vec3<u32>(0u, 0u, 0u), vec3<u32>(1u, 0u, 0u), vec3<u32>(0u, 1u, 0u), vec3<u32>(1u, 1u, 0u),
    vec3<u32>(0u, 0u, 1u), vec3<u32>(1u, 0u, 1u), vec3<u32>(0u, 1u, 1u), vec3<u32>(1u, 1u, 1u));
const EDGES = array<vec2<u32>, 12>(
    vec2<u32>(0u, 1u), vec2<u32>(2u, 3u), vec2<u32>(4u, 5u), vec2<u32>(6u, 7u),
    vec2<u32>(0u, 2u), vec2<u32>(1u, 3u), vec2<u32>(4u, 6u), vec2<u32>(5u, 7u),
    vec2<u32>(0u, 4u), vec2<u32>(1u, 5u), vec2<u32>(2u, 6u), vec2<u32>(3u, 7u));

// A symmetric 3×3 made diagonal by cyclic Jacobi rotations, the vectors in the columns of the second; as jacobi in
// DualContour.cpp, step for step.
struct Eigen {
    values: mat3x3<f32>,
    vectors: mat3x3<f32>,
};

fn jacobi(m: mat3x3<f32>) -> Eigen {
    var a = m;
    var v = mat3x3<f32>(vec3<f32>(1.0, 0.0, 0.0), vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(0.0, 0.0, 1.0));
    let pairs = array<vec2<u32>, 3>(vec2<u32>(0u, 1u), vec2<u32>(0u, 2u), vec2<u32>(1u, 2u));
    for (var sweep = 0; sweep < JACOBI_SWEEPS; sweep++) {
        for (var i = 0u; i < 3u; i++) {
            let p = pairs[i].x;
            let q = pairs[i].y;
            let apq = a[q][p];
            if (abs(apq) < 1e-12) { continue; }
            let theta = (a[q][q] - a[p][p]) / (2.0 * apq);
            let t = select(-1.0, 1.0, theta >= 0.0) / (abs(theta) + sqrt(theta * theta + 1.0));
            let c = 1.0 / sqrt(t * t + 1.0);
            let s = t * c;
            var r = mat3x3<f32>(vec3<f32>(1.0, 0.0, 0.0), vec3<f32>(0.0, 1.0, 0.0), vec3<f32>(0.0, 0.0, 1.0));
            r[p][p] = c;
            r[q][q] = c;
            r[q][p] = s;
            r[p][q] = -s;
            a = transpose(r) * a * r;
            v = v * r;
        }
    }
    return Eigen(a, v);
}

// The gradient of the program at p by four samples on a tetrahedron h away.
fn gradientAt(p: vec3<f32>, h: f32) -> vec3<f32> {
    return vec3<f32>(1.0, -1.0, -1.0) * sdfDistance(p + h * vec3<f32>(1.0, -1.0, -1.0)) +
           vec3<f32>(-1.0, -1.0, 1.0) * sdfDistance(p + h * vec3<f32>(-1.0, -1.0, 1.0)) +
           vec3<f32>(-1.0, 1.0, -1.0) * sdfDistance(p + h * vec3<f32>(-1.0, 1.0, -1.0)) +
           vec3<f32>(1.0, 1.0, 1.0) * sdfDistance(p + h * vec3<f32>(1.0, 1.0, 1.0));
}

// Mirrors dualContour (DualContour.cpp): every crossing refined on the program by false position with its gradient
// as the normal; the vertex at the QEF minimum from the mass point, at most REACH past the cell.
@compute @workgroup_size(64)
fn place(@builtin(workgroup_id) group: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>,
         @builtin(local_invocation_index) lane: u32) {
    let slot = group.x + group.y * groups.x;
    if (slot >= activeSlots()) { return; }
    let base = brickCoord(brickOf[slot]) * BRICK;
    let cell = params.origin.w;
    for (var c = lane; c < BRICK_CELLS; c += 64u) {
        let local = vec3<u32>(c % 8u, (c / 8u) % 8u, c / 64u);
        var d: array<f32, 8>;
        var inside = false;
        var outside = false;
        for (var k = 0u; k < 8u; k++) {
            d[k] = sampleAt(slot, local + CORNERS[k]);
            if (d[k] > 0.0) { inside = true; } else { outside = true; }
        }
        slotData[slot * SLOT_WORDS + BRICK_CORNERS + c] = NONE;
        if (!inside || !outside) { continue; }

        var points: array<vec3<f32>, 12>;
        var normals: array<vec3<f32>, 12>;
        var crossings = 0u;
        var normalSum = vec3<f32>(0.0);
        for (var e = 0u; e < 12u; e++) {
            let a = EDGES[e].x;
            let b = EDGES[e].y;
            if ((d[a] > 0.0) == (d[b] > 0.0)) { continue; }
            let pa = cornerPosition(base + local + CORNERS[a]);
            let pb = cornerPosition(base + local + CORNERS[b]);
            var lo = 0.0;
            var hi = 1.0;
            var flo = d[a];
            var fhi = d[b];
            var t = flo / (flo - fhi);
            for (var step = 0; step < REFINE_STEPS; step++) {
                let f = sdfDistance(mix(pa, pb, t));
                if ((f > 0.0) == (flo > 0.0)) { lo = t; flo = f; } else { hi = t; fhi = f; }
                t = lo + flo * (hi - lo) / (flo - fhi);
            }
            let g = gradientAt(mix(pa, pb, t), GRADIENT_STEP * cell);
            let size = length(g);
            points[crossings] = mix(vec3<f32>(CORNERS[a]), vec3<f32>(CORNERS[b]), t);
            normals[crossings] = select(vec3<f32>(0.0, 1.0, 0.0), g / size, size > 0.0);
            normalSum += normals[crossings];
            crossings += 1u;
        }

        var mass = vec3<f32>(0.0);
        for (var i = 0u; i < crossings; i++) { mass += points[i]; }
        mass /= f32(crossings);
        var ata = mat3x3<f32>(vec3<f32>(0.0), vec3<f32>(0.0), vec3<f32>(0.0));
        var atb = vec3<f32>(0.0);
        for (var i = 0u; i < crossings; i++) {
            let n = normals[i];
            ata += mat3x3<f32>(n * n.x, n * n.y, n * n.z);
            atb += n * dot(n, points[i] - mass);
        }
        let eigen = jacobi(ata);
        let largest = max(eigen.values[0][0], max(eigen.values[1][1], eigen.values[2][2]));
        var offset = vec3<f32>(0.0);
        for (var k = 0u; k < 3u; k++) {
            let value = eigen.values[k][k];
            if (value > TRUNCATE * largest && value > 1e-12) {
                offset += eigen.vectors[k] * (dot(eigen.vectors[k], atb) / value);
            }
        }
        let u = clamp(mass + offset, vec3<f32>(-REACH), vec3<f32>(1.0 + REACH));
        let position = params.origin.xyz + (vec3<f32>(base + local) + u) * cell;
        // The normal of the program at the vertex, as in dualContour.
        let g = gradientAt(position, GRADIENT_STEP * cell);
        let size = length(g);
        let normal = select(normalize(normalSum), g / size, size > 0.0);

        let index = atomicAdd(&counters.vertices, 1u);
        if (index >= params.capacity.y) { continue; }
        // The face of the program at the vertex, exact as f32: connect draws the tangent edges between faces.
        vertices[index] = Vertex(vec4<f32>(position, f32(sdfFace(position))), vec4<f32>(normal, 0.0));
        slotData[slot * SLOT_WORDS + BRICK_CORNERS + c] = index;
    }
}

fn vertexOfCell(cell: vec3<u32>) -> u32 {
    let b = cell / BRICK;
    let slot = slotOf[(b.z * params.bricks.y + b.y) * params.bricks.x + b.x];
    if (slot == NONE) { return NONE; }
    let local = cell % BRICK;
    return cellVertexAt(slot, (local.z * 8u + local.y) * 8u + local.x);
}

fn unit(axis: u32) -> vec3<u32> {
    var e = vec3<u32>(0u);
    e[axis] = 1u;
    return e;
}

// The quad of the grid edge from corner s along axis d (as connect makes it), or no
// normal (w 0) when connect makes none there.
fn quadNormal(s: vec3<u32>, d: u32) -> vec4<f32> {
    let cells = params.bricks.xyz * BRICK;
    let b = (d + 1u) % 3u;
    let c = (d + 2u) % 3u;
    if (s[d] >= cells[d] || s[b] == 0u || s[c] == 0u || s[b] >= cells[b] || s[c] >= cells[c]) {
        return vec4<f32>(0.0);
    }
    let brick = s / BRICK;
    let slot = slotOf[(brick.z * params.bricks.y + brick.y) * params.bricks.x + brick.x];
    if (slot == NONE) { return vec4<f32>(0.0); }
    let local = s % BRICK;
    let near = sampleAt(slot, local) > 0.0;
    let far = sampleAt(slot, local + unit(d)) > 0.0;
    if (near == far) { return vec4<f32>(0.0); }
    let q0 = vertexOfCell(s - unit(b) - unit(c));
    let q1 = vertexOfCell(s - unit(c));
    let q2 = vertexOfCell(s);
    let q3 = vertexOfCell(s - unit(b));
    if (q0 == NONE || q1 == NONE || q2 == NONE || q3 == NONE) { return vec4<f32>(0.0); }
    let n = cross(vertices[q2].position.xyz - vertices[q0].position.xyz,
                  vertices[q3].position.xyz - vertices[q1].position.xyz);
    let size = length(n);
    if (size == 0.0) { return vec4<f32>(0.0); }
    return vec4<f32>(select(-n, n, far) / size, 1.0);
}

// How well a triangle agrees with its vertices' normals: its unit normal against their sum.
fn agreement(a: u32, b: u32, c: u32) -> f32 {
    let n = cross(vertices[b].position.xyz - vertices[a].position.xyz,
                  vertices[c].position.xyz - vertices[a].position.xyz);
    let size = length(n);
    if (size == 0.0) { return -1.0; }
    return dot(n / size, normalize(vertices[a].normal.xyz + vertices[b].normal.xyz + vertices[c].normal.xyz));
}

fn faceOfVertex(v: u32) -> u32 { return u32(vertices[v].position.w); }

// Where the face changes along the quad side between vertices a and b, and the cosine between the faces there: the
// point bisected on the program from the smaller index, so the two quads of the side find the same one; each face's
// normal a little to its side of the point.
fn faceChange(a: u32, b: u32) -> vec4<f32> {
    let first = min(a, b);
    let last = max(a, b);
    let start = faceOfVertex(first);
    let pa = vertices[first].position.xyz;
    let pb = vertices[last].position.xyz;
    var lo = 0.0;
    var hi = 1.0;
    for (var step = 0; step < FACE_STEPS; step++) {
        let t = 0.5 * (lo + hi);
        if (sdfFace(mix(pa, pb, t)) == start) { lo = t; } else { hi = t; }
    }
    let point = mix(pa, pb, 0.5 * (lo + hi));
    let cell = params.origin.w;
    let along = normalize(pb - pa) * FACE_REACH * cell;
    let na = gradientAt(point - along, FACE_STEP * cell);
    let nb = gradientAt(point + along, FACE_STEP * cell);
    let size = length(na) * length(nb);
    return vec4<f32>(point, select(1.0, dot(na, nb) / size, size > 0.0));
}

// A line between two faces across a quad: from the point on one side where the face changes to the point on another;
// four such sides — two crossing lines, three — each to their middle. The cosine between the faces at its start tells
// the renderer a crease from a tangent edge.
fn faceLine(start: vec4<f32>, end: vec3<f32>) {
    let at = atomicAdd(&counters.edges, 1u);
    if (at < params.capacity.w) {
        edges[at] = Edge(0u, 0u, EDGE_FACE, 0u, start, vec4<f32>(end, 1.0));
    }
}

fn quadFaceLines(q: array<u32, 4>) {
    let f0 = faceOfVertex(q[0]);
    if (f0 == faceOfVertex(q[1]) && f0 == faceOfVertex(q[2]) && f0 == faceOfVertex(q[3])) { return; }
    var points: array<vec4<f32>, 4>;
    var count = 0u;
    for (var k = 0u; k < 4u; k++) {
        let a = q[k];
        let b = q[(k + 1u) % 4u];
        if (faceOfVertex(a) != faceOfVertex(b)) {
            points[count] = faceChange(a, b);
            count += 1u;
        }
    }
    if (count == 2u) {
        faceLine(points[0], points[1].xyz);
        return;
    }
    if (count == 4u) {
        // Four faces meet at a point (a face's corner): two lines cross, each joins opposite sides.
        faceLine(points[0], points[2].xyz);
        faceLine(points[1], points[3].xyz);
        return;
    }
    let middle = (points[0].xyz + points[1].xyz + points[2].xyz) / 3.0;
    for (var i = 0u; i < count; i++) {
        faceLine(points[i], middle);
    }
}

// An edge belongs to the brick of its start corner; its quad joins the four cells around
// it and faces the side where the region lies (as in dualContour).
@compute @workgroup_size(64)
fn connect(@builtin(workgroup_id) group: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>,
           @builtin(local_invocation_index) lane: u32) {
    let slot = group.x + group.y * groups.x;
    if (slot >= activeSlots()) { return; }
    let base = brickCoord(brickOf[slot]) * BRICK;
    let cells = params.bricks.xyz * BRICK;
    for (var k = lane; k < 3u * BRICK_CELLS; k += 64u) {
        let a = k / BRICK_CELLS;
        let b = (a + 1u) % 3u;
        let c = (a + 2u) % 3u;
        let corner = k % BRICK_CELLS;
        let local = vec3<u32>(corner % 8u, (corner / 8u) % 8u, corner / 64u);
        let p = base + local;
        if (p[a] >= cells[a] || p[b] == 0u || p[c] == 0u) { continue; }
        var e = vec3<u32>(0u);
        e[a] = 1u;
        let near = sampleAt(slot, local) > 0.0;
        let far = sampleAt(slot, local + e) > 0.0;
        if (near == far) { continue; }

        var eb = vec3<u32>(0u);
        eb[b] = 1u;
        var ec = vec3<u32>(0u);
        ec[c] = 1u;
        let q0 = vertexOfCell(p - eb - ec);
        let q1 = vertexOfCell(p - ec);
        let q2 = vertexOfCell(p);
        let q3 = vertexOfCell(p - eb);
        if (q0 == NONE || q1 == NONE || q2 == NONE || q3 == NONE) { continue; }
        quadFaceLines(array<u32, 4>(q0, q1, q2, q3));
        let at = atomicAdd(&counters.indices, 6u);
        if (at + 6u > params.capacity.z) { continue; }
        // Counter-clockwise from the face, then along the diagonal whose triangles agree better with their vertices'
        // normals (DualContour::splitQuad): on a sharp edge, the one along it.
        var q = array<u32, 4>(q0, q1, q2, q3);
        if (!far) { q[1] = q3; q[3] = q1; }
        let along02 = min(agreement(q[0], q[1], q[2]), agreement(q[0], q[2], q[3]));
        let along13 = min(agreement(q[1], q[2], q[3]), agreement(q[1], q[3], q[0]));
        if (along02 >= along13) {
            indices[at] = q[0]; indices[at + 1u] = q[1]; indices[at + 2u] = q[2];
            indices[at + 3u] = q[0]; indices[at + 4u] = q[2]; indices[at + 5u] = q[3];
        } else {
            indices[at] = q[1]; indices[at + 1u] = q[2]; indices[at + 2u] = q[3];
            indices[at + 3u] = q[1]; indices[at + 4u] = q[3]; indices[at + 5u] = q[0];
        }
    }
}

// An edge of the mesh joins the vertices of two neighbouring cells; its faces are the quads
// of the crossed grid edges on the face between those cells.
@compute @workgroup_size(64)
fn outline(@builtin(workgroup_id) group: vec3<u32>, @builtin(num_workgroups) groups: vec3<u32>,
           @builtin(local_invocation_index) lane: u32) {
    let slot = group.x + group.y * groups.x;
    if (slot >= activeSlots()) { return; }
    let base = brickCoord(brickOf[slot]) * BRICK;
    let cells = params.bricks.xyz * BRICK;
    for (var k = lane; k < 3u * BRICK_CELLS; k += 64u) {
        let a = k / BRICK_CELLS;
        let index = k % BRICK_CELLS;
        let cell = base + vec3<u32>(index % 8u, (index / 8u) % 8u, index / 64u);
        if (cell[a] + 1u >= cells[a]) { continue; }
        let v0 = cellVertexAt(slot, index);
        let v1 = vertexOfCell(cell + unit(a));
        if (v0 == NONE || v1 == NONE) { continue; }

        let b = (a + 1u) % 3u;
        let c = (a + 2u) % 3u;
        let q = cell + unit(a);
        let candidates = array<vec4<f32>, 4>(
            quadNormal(q, b), quadNormal(q + unit(c), b), quadNormal(q, c), quadNormal(q + unit(b), c));
        var normals = array<vec4<f32>, 2>(vec4<f32>(0.0), vec4<f32>(0.0));
        var found = 0u;
        for (var i = 0u; i < 4u; i++) {
            if (candidates[i].w > 0.0 && found < 2u) {
                normals[found] = candidates[i];
                found += 1u;
            }
        }
        if (found == 0u) { continue; }
        let at = atomicAdd(&counters.edges, 1u);
        if (at < params.capacity.w) {
            edges[at] = Edge(v0, v1, EDGE_OUTLINE, 0u, normals[0], normals[1]);
        }
    }
}
