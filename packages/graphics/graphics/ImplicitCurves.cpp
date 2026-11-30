#include "ImplicitCurves.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <boundariescpu/Geometry.hpp>
#include <lattice-tools/Exception.hpp>

namespace {
using Error = Lattice::Exception<ImplicitIntersection>;
constexpr std::array<glm::uvec3, 8> corners{
    {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}, {0, 0, 1}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}}};
constexpr std::array<std::array<int, 4>, 6> tetrahedra{
    {{0, 1, 3, 7}, {0, 3, 2, 7}, {0, 2, 6, 7}, {0, 6, 4, 7}, {0, 4, 5, 7}, {0, 5, 1, 7}}};
constexpr std::array<glm::ivec3, 4> faces{{{0, 1, 2}, {0, 1, 3}, {0, 2, 3}, {1, 2, 3}}};

struct Fields {
    Boundaries::Cpu::Geometry first, second;
    glm::dvec2 levels;
    glm::dvec2 value(glm::dvec3 p) const { return glm::dvec2(first.distance(p), second.distance(p)) + levels; }
};

std::optional<glm::dvec3> faceRoot(const std::array<glm::dvec3, 3>& p, const std::array<glm::dvec2, 3>& f) {
    const glm::dvec2 a = f[1] - f[0], b = f[2] - f[0];
    const double det = a.x * b.y - a.y * b.x;
    if (std::abs(det) <= 1e-12 * std::max(glm::length(a) * glm::length(b), 1e-30)) return {};
    const double u = (b.x * f[0].y - b.y * f[0].x) / det;
    const double v = (a.y * f[0].x - a.x * f[0].y) / det;
    if (u < -1e-8 || v < -1e-8 || u + v > 1 + 1e-8) return {};
    return p[0] + u * (p[1] - p[0]) + v * (p[2] - p[0]);
}

glm::dvec3 refine(const Fields& field, glm::dvec3 p, double cell, double tolerance) {
    const auto original = p;
    const double h = std::max(cell * 0.01, tolerance * 0.1);
    for (int i = 0; i < 8; ++i) {
        const auto f = field.value(p);
        if (glm::length(f) < tolerance * 0.001) break;
        glm::dvec3 a, b;
        for (int axis = 0; axis < 3; ++axis) {
            glm::dvec3 delta{0};
            delta[axis] = h;
            const auto derivative = (field.value(p + delta) - field.value(p - delta)) / (2 * h);
            a[axis] = derivative.x;
            b[axis] = derivative.y;
        }
        const double aa = glm::dot(a, a), ab = glm::dot(a, b), bb = glm::dot(b, b), det = aa * bb - ab * ab;
        if (det < aa * bb * 1e-10) break;
        const auto step = ((bb * f.x - ab * f.y) * a + (aa * f.y - ab * f.x) * b) / det;
        p -= step;
        if (glm::length(p - original) > cell) return original;
    }
    return p;
}

std::vector<MeshEdge> cellCurves(const Fields& field, glm::dvec3 origin, glm::dvec3 size, double tolerance) {
    std::array<glm::dvec3, 8> p;
    std::array<glm::dvec2, 8> f;
    for (size_t i = 0; i < 8; ++i) {
        p[i] = origin + glm::dvec3(corners[i]) * size;
        f[i] = field.value(p[i]);
    }
    std::vector<MeshEdge> result;
    for (const auto& tet : tetrahedra) {
        std::vector<glm::dvec3> roots;
        for (const auto& face : faces) {
            const int a = tet[face.x], b = tet[face.y], c = tet[face.z];
            if (auto root = faceRoot({p[a], p[b], p[c]}, {f[a], f[b], f[c]})) roots.push_back(*root);
        }
        double longest = 0;
        glm::dvec3 a{0}, b{0};
        for (const auto x : roots)
            for (const auto y : roots)
                if (const auto length = glm::length(x - y); length > longest) {
                    longest = length;
                    a = x;
                    b = y;
                }
        if (longest < glm::length(size) * 1e-8) continue;
        a = refine(field, a, glm::length(size), tolerance);
        b = refine(field, b, glm::length(size), tolerance);
        result.push_back(
            {.first = glm::vec3(a), .second = glm::vec3(b), .end = float(glm::length(b - a)), .kind = MeshEdge::Sharp});
    }
    return result;
}

class Tracer {
public:
    Tracer(const ImplicitIntersection& curve, const Boundaries::Space& space, double tolerance)
        : field_{Boundaries::Cpu::Geometry{curve.first},
                 Boundaries::Cpu::Geometry{curve.second},
                 {curve.firstLevel, curve.secondLevel}},
          tolerance_(tolerance),
          cell_(0.5 * std::sqrt(tolerance * std::max({space.size().x, space.size().y, space.size().z}))) {}
    std::vector<MeshEdge> trace(const Boundaries::Space& space) {
        visit(space.origin(), space.size(), 0);
        return std::move(edges_);
    }

private:
    void visit(glm::dvec3 origin, glm::dvec3 size, int depth) {
        if (++visited_ > 2000000) throw Error("implicit curve cannot be resolved at this accuracy");
        const double radius = glm::length(size) * 0.5;
        const auto center = field_.value(origin + size * 0.5);
        if (std::abs(center.x) > radius * 1.001 || std::abs(center.y) > radius * 1.001) return;
        const double side = std::max({size.x, size.y, size.z});
        if (side <= cell_) {
            auto edges = cellCurves(field_, origin, size, tolerance_);
            const bool accurate = std::ranges::all_of(edges, [&](const auto& e) {
                return glm::length(field_.value(glm::dvec3(e.first + e.second) * 0.5)) <= tolerance_;
            });
            if ((!edges.empty() && accurate) || side <= tolerance_ || depth >= 20) {
                edges_.insert(edges_.end(), edges.begin(), edges.end());
                return;
            }
        }
        for (const auto corner : corners) visit(origin + glm::dvec3(corner) * size * 0.5, size * 0.5, depth + 1);
    }
    Fields field_;
    double tolerance_, cell_;
    size_t visited_ = 0;
    std::vector<MeshEdge> edges_;
};
}

std::vector<MeshEdge> implicitCurves(const ImplicitIntersection& curve, const Boundaries::Space& space,
                                     double tolerance) {
    const bool same = curve.first.code.size() == curve.second.code.size() &&
                      std::equal(curve.first.code.begin(), curve.first.code.end(), curve.second.code.begin(),
                                 [](const auto& a, const auto& b) {
                                     return a.op == b.op && a.scale == b.scale &&
                                            std::memcmp(a.local, b.local, sizeof(a.local)) == 0 &&
                                            std::memcmp(a.params, b.params, sizeof(a.params)) == 0;
                                 });
    if (same) return {}; // identical level surfaces overlap or are disjoint; neither case defines a curve
    return Tracer{curve, space, tolerance}.trace(space);
}
