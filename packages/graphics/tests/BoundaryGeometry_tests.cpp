#include <lattice-test/Tests.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <boundaries/Shape.hpp>
#include <boundariescpu/Geometry.hpp>
#include <graphics/BrepMesh.hpp>

namespace {
using Boundaries::Shape;
const Boundaries::Space space{glm::vec3(-2), glm::vec3(4)};
constexpr double tolerance = 0.001;

MeshData build(const Shape& shape, double error = tolerance) {
    auto result = Brep::mesh(shape.compile(), space, error);
    REQUIRE(result.has_value(), "ordinary CSG has an analytic surface");
    REQUIRE(result->edges.has_value(), "the frame is explicit, including a frame with no curves");
    return std::move(*result);
}

void onSurface(const MeshData& mesh, const Shape& shape) {
    const Boundaries::Cpu::Geometry field{shape};
    for (const auto& v : mesh.vertices) {
        REQUIRE(std::abs(field.distance(v.position)) < 1e-4f, "vertices are on the original implicit surface");
        REQUIRE(glm::length(v.normal) > 0.99f, "surface normals are defined, including at poles");
    }
    for (size_t i = 0; i < mesh.indices.size(); i += 3) {
        const auto& a = mesh.vertices[mesh.indices[i]];
        const auto& b = mesh.vertices[mesh.indices[i + 1]];
        const auto& c = mesh.vertices[mesh.indices[i + 2]];
        const auto normal = glm::cross(b.position - a.position, c.position - a.position);
        if (glm::length(normal) < 1e-10f) continue;
        const auto center = (a.position + b.position + c.position) / 3.0f;
        REQUIRE(glm::dot(normal, field.normal(center)) > 0, "triangle orientation faces the region");
        REQUIRE(glm::dot(normal, a.normal + b.normal + c.normal) > 0, "shading normals agree with the surface");
    }
    for (const auto& edge : *mesh.edges) {
        REQUIRE(std::abs(field.distance(edge.first)) < 1e-4f, "a curve is on the original surface");
        REQUIRE(edge.end > edge.begin, "curve parameters increase");
    }
}

void closedCurves(const std::vector<MeshEdge>& edges) {
    std::map<std::tuple<long, long, long>, int> degree;
    for (const auto& edge : edges)
        for (const auto p : {edge.first, edge.second})
            ++degree[{std::lround(p.x * 1e5), std::lround(p.y * 1e5), std::lround(p.z * 1e5)}];
    for (const auto& [point, count] : degree) REQUIRE(count >= 2, "the frame has no dangling segments");
}

TEST(Graphics_boundaryFrameComesFromTheFormula, Lattice::Fixture) {
    const Shape cube = Shape::box(glm::vec3(0.6f)).rotated(glm::quat(glm::radians(glm::vec3(25, 35, 10))));
    const auto coarse = build(cube, 0.02), fine = build(cube, 0.0001);
    REQUIRE(coarse.edges->size() == 12 && fine.edges->size() == 12,
            "a rotated cube has exactly twelve edges at any accuracy");
    closedCurves(*fine.edges);
    onSurface(fine, cube);
    const auto sphere = build(Shape::sphere(0.7f));
    REQUIRE(sphere.edges->empty(), "a sphere has neither a silhouette nor artificial meridians");
    onSurface(sphere, Shape::sphere(0.7f));
    const Shape joined =
        Shape::box(glm::vec3(0.7f)).translated({-0.3f, 0, 0}) | Shape::box(glm::vec3(0.7f)).translated({0.3f, 0, 0});
    REQUIRE(build(joined).edges->size() == 12, "coplanar boolean fragments create no artificial patch boundaries");
}

TEST(Graphics_boundaryCircularAndTangentEdges, Lattice::Fixture) {
    const Shape cylinder = Shape::cylinder(0.7f, 0.8f);
    const auto data = build(cylinder);
    REQUIRE(data.edges->size() > 20, "the circular rims are tessellated");
    for (const auto& e : *data.edges) {
        REQUIRE(e.kind == MeshEdge::Sharp, "the rims of a cylinder are sharp");
        REQUIRE(std::abs(std::abs(e.first.y) - 0.8f) < 1e-5f, "there are only two rims, no longitudinal seam");
    }
    closedCurves(*data.edges);
    onSurface(data, cylinder);
    const Shape rounded = Shape::box(glm::vec3(0.7f)).rounded(0.2f);
    const auto smooth = build(rounded);
    REQUIRE(!smooth.edges->empty(), "the boundaries of rounded patches exist");
    for (const auto& e : *smooth.edges) REQUIRE(e.kind == MeshEdge::Tangent, "rounding meets its neighbors smoothly");
    closedCurves(*smooth.edges);
    onSurface(smooth, rounded);
    const Shape capsule = Shape::capsule({-0.6f, -0.3f, 0}, {0.7f, 0.4f, 0.1f}, 0.2f).scaled(0.8f);
    const auto caps = build(capsule);
    REQUIRE(!caps.edges->empty(), "a transformed capsule retains its two circles of tangency");
    for (const auto& edge : *caps.edges) REQUIRE(edge.kind == MeshEdge::Tangent, "the capsule's joins are tangent");
    closedCurves(*caps.edges);
    onSurface(caps, capsule);
}

TEST(Graphics_boundaryBooleansKeepSmallFeaturesAndConics, Lattice::Fixture) {
    const Shape cut = Shape::box(glm::vec3(0.8f)) - Shape::cylinder(0.025f, 1.2f);
    const auto data = build(cut, 0.0001);
    size_t hole = 0;
    for (const auto& e : *data.edges) hole += std::abs(glm::length(glm::vec2(e.first.x, e.first.z)) - 0.025f) < 1e-5f;
    REQUIRE(hole > 10, "a hole much smaller than the old cell still has both rims");
    closedCurves(*data.edges);
    onSurface(data, cut);
    const Shape oblique = Shape::cylinder(0.7f, 1) & Shape::halfSpace(glm::normalize(glm::vec3(0.4f, 1, 0.2f)), 0);
    const auto ellipse = build(oblique);
    closedCurves(*ellipse.edges);
    onSurface(ellipse, oblique);
}

TEST(Graphics_boundaryOffsetsAndShellsPreserveTheFormula, Lattice::Fixture) {
    const Shape shell = Shape::sphere(0.7f).shell(0.08f);
    const auto layer = build(shell);
    REQUIRE(layer.edges->empty(), "the two sides of a spherical shell have no seams");
    onSurface(layer, shell);
    const Shape rounded = Shape::cylinder(0.7f, 0.8f).rounded(0.15f) - Shape::sphere(0.4f);
    const auto data = build(rounded);
    closedCurves(*data.edges);
    onSurface(data, rounded);
    const auto empty = build(Shape::sphere(0.2f) & Shape::sphere(0.2f).translated({1, 0, 0}));
    REQUIRE(empty.indices.empty() && empty.edges->empty(), "an empty boolean result is an empty mesh");
}

TEST(Graphics_boundaryMaximumRoundingPreservesTheFormula, Lattice::Fixture) {
    const Shape sphere = Shape::box(glm::vec3(0.7f)).rounded(0.7f);
    const auto ball = build(sphere);
    REQUIRE(ball.edges->empty(), "rounding a cube to its half-size produces a sphere without seams");
    onSurface(ball, sphere);
    for (const Shape shape :
         {Shape::box({0.7f, 0.7f, 1.1f}).rounded(0.7f), Shape::box({0.7f, 0.9f, 1.1f}).rounded(0.7f),
          Shape::cylinder(0.7f, 0.9f).rounded(0.7f), Shape::cylinder(0.9f, 0.7f).rounded(0.7f)}) {
        const auto data = build(shape);
        onSurface(data, shape);
        closedCurves(*data.edges);
    }
}

TEST(Graphics_boundaryClippingMakesNoArtificialWalls, Lattice::Fixture) {
    const Shape tube = Shape::infiniteCylinder(0.7f);
    const auto data = build(tube);
    REQUIRE(data.edges->empty(), "clipping an infinite tube creates neither cap rims nor seams");
    REQUIRE(!data.indices.empty(), "the tube still has its cylindrical wall");
    onSurface(data, tube);
}

TEST(Graphics_boundarySmoothUnionKeepsItsImplicitSurface, Lattice::Fixture) {
    const Shape shape = Shape::smoothUnion(Shape::sphere(0.7f), Shape::sphere(0.7f).translated({1.1f, 0, 0}), 0.4f);
    REQUIRE(!Brep::mesh(shape.compile(), space, tolerance), "a polynomial blend is not replaced by a circular fillet");
    const auto edges = Brep::curves(shape.compile(), space, tolerance);
    REQUIRE(!edges.empty(), "the blend has geometric boundaries with its original sphere patches");
    for (const auto& edge : edges) REQUIRE(edge.kind == MeshEdge::Tangent, "blend boundaries are tangent edges");
    closedCurves(edges);
}

TEST(Graphics_boundaryIntersectionsWithSmoothSurfaces, Lattice::Fixture) {
    const Shape blend = Shape::smoothUnion(Shape::sphere(0.7f), Shape::sphere(0.7f).translated({1.1f, 0, 0}), 0.4f);
    const Shape cut = blend & Shape::halfSpace({0, 1, 0}, 0);
    const auto edges = Brep::curves(cut.compile(), space, 0.005);
    REQUIRE(!edges.empty(), "a plane cutting a smooth blend has an intersection frame");
    const Boundaries::Cpu::Geometry field{cut};
    size_t sharp = 0;
    for (const auto& edge : edges) {
        if (edge.kind != MeshEdge::Sharp) continue;
        ++sharp;
        REQUIRE(std::abs(edge.first.y) < 0.025f, "the new sharp curve lies in the cutting plane");
        REQUIRE(std::abs(field.distance(edge.first)) < 0.025f, "the curve belongs to the original expression");
    }
    REQUIRE(sharp > 20, "the implicit intersection is traced, not silently omitted");
    closedCurves(edges);
}
}
