#include "DualContour.hpp"

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

#include <glm/geometric.hpp>
#include <glm/mat3x3.hpp>
#include <lattice-tools/Exception.hpp>

namespace {

constexpr uint32_t NoVertex = ~0u;

constexpr std::array<glm::uvec3, 8> Corners{
    {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}, {0, 0, 1}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}}};

constexpr std::array<std::array<uint32_t, 2>, 12> Edges{
    {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}}};

// A symmetric 3×3 made diagonal by cyclic Jacobi rotations: its diagonal is then the eigenvalues, the columns of `v`
// the vectors. Fixed sweeps, so the GPU takes the same steps (SdfMesher.wgsl).
constexpr int JacobiSweeps = 5;

void jacobi(glm::mat3& a, glm::mat3& v) {
    v = glm::mat3(1.0f);
    constexpr std::array<std::array<int, 2>, 3> Pairs{{{0, 1}, {0, 2}, {1, 2}}};
    for (int sweep = 0; sweep < JacobiSweeps; ++sweep)
        for (const auto [p, q] : Pairs) {
            const float apq = a[q][p];
            if (std::abs(apq) < 1e-12f) continue;
            const float theta = (a[q][q] - a[p][p]) / (2.0f * apq);
            const float t = (theta >= 0.0f ? 1.0f : -1.0f) / (std::abs(theta) + std::sqrt(theta * theta + 1.0f));
            const float c = 1.0f / std::sqrt(t * t + 1.0f), s = t * c;
            glm::mat3 r(1.0f);
            r[p][p] = c, r[q][q] = c, r[q][p] = s, r[p][q] = -s;
            a = glm::transpose(r) * a * r;
            v = v * r;
        }
}

// The gradient of `distance` at p by four samples on a tetrahedron h away.
glm::vec3 gradientAt(const std::function<float(glm::vec3)>& distance, glm::vec3 p, float h) {
    constexpr std::array<glm::vec3, 4> K{{{1, -1, -1}, {-1, -1, 1}, {-1, 1, -1}, {1, 1, 1}}};
    glm::vec3 g{0.0f};
    for (const glm::vec3& k : K) g += k * distance(p + h * k);
    return g;
}

}

glm::vec3 DualContour::solveQef(std::span<const glm::vec3> points, std::span<const glm::vec3> normals) {
    glm::vec3 mass{0.0f};
    for (const glm::vec3& p : points) mass += p;
    mass /= float(points.size());
    glm::mat3 ata(0.0f);
    glm::vec3 atb{0.0f};
    for (size_t i = 0; i < points.size(); ++i) {
        const glm::vec3 n = normals[i];
        ata += glm::mat3(n * n.x, n * n.y, n * n.z);
        atb += n * glm::dot(n, points[i] - mass);
    }
    glm::mat3 v;
    jacobi(ata, v);
    const float largest = std::max({ata[0][0], ata[1][1], ata[2][2]});
    glm::vec3 offset{0.0f};
    for (int k = 0; k < 3; ++k)
        if (ata[k][k] > Truncate * largest && ata[k][k] > 1e-12f) offset += v[k] * (glm::dot(v[k], atb) / ata[k][k]);
    return glm::clamp(mass + offset, glm::vec3(-Reach), glm::vec3(1.0f + Reach));
}

std::pair<std::array<uint32_t, 3>, std::array<uint32_t, 3>> DualContour::splitQuad(const MeshData& mesh,
                                                                                   std::array<uint32_t, 4> q) {
    // How well a triangle agrees with its vertices' normals: its unit normal against their sum.
    const auto agreement = [&](uint32_t a, uint32_t b, uint32_t c) {
        const auto& va = mesh.vertices[a];
        const auto& vb = mesh.vertices[b];
        const auto& vc = mesh.vertices[c];
        const glm::vec3 n = glm::cross(vb.position - va.position, vc.position - va.position);
        const float length = glm::length(n);
        return length > 0.0f ? glm::dot(n / length, glm::normalize(va.normal + vb.normal + vc.normal)) : -1.0f;
    };
    const float along02 = std::min(agreement(q[0], q[1], q[2]), agreement(q[0], q[2], q[3]));
    const float along13 = std::min(agreement(q[1], q[2], q[3]), agreement(q[1], q[3], q[0]));
    if (along02 >= along13) return {{q[0], q[1], q[2]}, {q[0], q[2], q[3]}};
    return {{q[1], q[2], q[3]}, {q[1], q[3], q[0]}};
}

MeshData dualContour(const SurfaceGrid& grid, std::span<const float> samples,
                     const std::function<float(glm::vec3)>& distance) {
    using Error = Lattice::Exception<SurfaceGrid>;
    if (samples.size() != grid.sampleCount())
        throw Error("{} samples for a grid of {} corners", samples.size(), grid.sampleCount());

    const glm::uvec3 n = grid.corners();
    const auto sample = [&](glm::uvec3 p) { return samples[(size_t(p.z) * n.y + p.y) * n.x + p.x]; };
    const auto cellIndex = [&](glm::uvec3 c) { return (size_t(c.z) * grid.cells.y + c.y) * grid.cells.x + c.x; };
    const float h = DualContour::GradientStep * grid.cellSize.x;

    MeshData mesh;
    std::vector<uint32_t> vertexOf(size_t(grid.cells.x) * grid.cells.y * grid.cells.z, NoVertex);
    for (uint32_t z = 0; z < grid.cells.z; ++z)
        for (uint32_t y = 0; y < grid.cells.y; ++y)
            for (uint32_t x = 0; x < grid.cells.x; ++x) {
                const glm::uvec3 cell{x, y, z};
                std::array<float, 8> d;
                bool inside = false, outside = false;
                for (size_t k = 0; k < 8; ++k) {
                    d[k] = sample(cell + Corners[k]);
                    (d[k] > 0.0f ? inside : outside) = true;
                }
                if (!inside || !outside) continue;

                std::array<glm::vec3, 12> points, normals;
                size_t crossings = 0;
                glm::vec3 normalSum{0.0f};
                for (const auto [a, b] : Edges) {
                    if ((d[a] > 0.0f) == (d[b] > 0.0f)) continue;
                    const glm::vec3 pa = grid.corner(cell + Corners[a]), pb = grid.corner(cell + Corners[b]);
                    // False position on the program: the bracket keeps the sign change.
                    float lo = 0.0f, hi = 1.0f, flo = d[a], fhi = d[b];
                    float t = flo / (flo - fhi);
                    for (int step = 0; step < DualContour::RefineSteps; ++step) {
                        const float f = distance(glm::mix(pa, pb, t));
                        if ((f > 0.0f) == (flo > 0.0f))
                            lo = t, flo = f;
                        else
                            hi = t, fhi = f;
                        t = lo + flo * (hi - lo) / (flo - fhi);
                    }
                    const glm::vec3 g = gradientAt(distance, glm::mix(pa, pb, t), h);
                    const float length = glm::length(g);
                    points[crossings] = glm::mix(glm::vec3(Corners[a]), glm::vec3(Corners[b]), t);
                    normals[crossings] = length > 0.0f ? g / length : glm::vec3(0.0f, 1.0f, 0.0f);
                    normalSum += normals[crossings];
                    ++crossings;
                }
                const glm::vec3 local =
                    DualContour::solveQef(std::span(points).first(crossings), std::span(normals).first(crossings));
                const glm::vec3 position = grid.origin + (glm::vec3(cell) + local) * grid.cellSize;
                // The normal of the program at the vertex: on a face exactly the face's, near an edge not a blend of
                // both (a blend under the crease angle would light the face with its neighbour's light).
                glm::vec3 normal = gradientAt(distance, position, h);
                const float length = glm::length(normal);
                normal = length > 0.0f ? normal / length : glm::normalize(normalSum);
                vertexOf[cellIndex(cell)] = uint32_t(mesh.vertices.size());
                mesh.vertices.push_back({.position = position, .normal = normal});
            }

    // An edge along axis a from p to p + e_a is shared by the cells p − e_b − e_c … p; its
    // quad faces +a when the region lies at the far end. (a, b, c) is a cyclic triple.
    for (uint32_t a = 0; a < 3; ++a) {
        const uint32_t b = (a + 1) % 3, c = (a + 2) % 3;
        glm::uvec3 e{0u};
        e[a] = 1;
        for (uint32_t z = 0; z < n.z; ++z)
            for (uint32_t y = 0; y < n.y; ++y)
                for (uint32_t x = 0; x < n.x; ++x) {
                    const glm::uvec3 p{x, y, z};
                    if (p[a] + 1 >= n[a] || p[b] == 0 || p[c] == 0 || p[b] + 1 >= n[b] || p[c] + 1 >= n[c]) continue;
                    const bool near = sample(p) > 0.0f, far = sample(p + e) > 0.0f;
                    if (near == far) continue;
                    const auto vertex = [&](uint32_t db, uint32_t dc) {
                        glm::uvec3 cell = p;
                        cell[b] -= db;
                        cell[c] -= dc;
                        return vertexOf[cellIndex(cell)];
                    };
                    std::array quad{vertex(1, 1), vertex(0, 1), vertex(0, 0), vertex(1, 0)};
                    if (!far) std::swap(quad[1], quad[3]);
                    const auto [first, second] = DualContour::splitQuad(mesh, quad);
                    mesh.indices.insert(mesh.indices.end(), first.begin(), first.end());
                    mesh.indices.insert(mesh.indices.end(), second.begin(), second.end());
                }
    }
    return mesh;
}
