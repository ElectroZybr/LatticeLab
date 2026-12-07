#include "BrepMesh.hpp"

#include <algorithm>
#include <cmath>
#include <span>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Tool.hxx>
#include <Geom2d_Curve.hxx>
#include <GCPnts_QuasiUniformDeflection.hxx>
#include <Poly_PolygonOnTriangulation.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopoDS.hxx>
#include <boundariescpu/Geometry.hpp>
#include <lattice-tools/Exception.hpp>
#include "BrepProgram.hpp"
#include "CurveGraph.hpp"

namespace Brep {
namespace {
using Error = Lattice::Exception<Boundaries::Program>;

glm::vec3 vector(const gp_Pnt& p) { return {p.X(), p.Y(), p.Z()}; }
glm::vec3 vector(const gp_Dir& p) { return {p.X(), p.Y(), p.Z()}; }

glm::vec3 surfaceNormal(BRepAdaptor_Surface& surface, double u, double v) {
    gp_Pnt p;
    gp_Vec du, dv;
    surface.D1(u, v, p, du, dv);
    auto normal = du.Crossed(dv);
    if (normal.SquareMagnitude() < 1e-20) {
        // Poles have a well-defined limiting normal although the parametrization's first derivatives vanish.
        const double mid = 0.5 * (surface.FirstVParameter() + surface.LastVParameter());
        surface.D1(u, v + std::copysign(1e-7, mid - v), p, du, dv);
        normal = du.Crossed(dv);
    }
    if (normal.SquareMagnitude() < 1e-20) throw Error("undefined normal of a boundary surface");
    return vector(gp_Dir(normal));
}

// Clipping the infinite primitives to Space creates artificial closing faces. They are neither walls nor edges.
bool realFace(const TopoDS_Face& face, const Boundaries::Cpu::Geometry& field, double tolerance) {
    TopLoc_Location location;
    const auto mesh = BRep_Tool::Triangulation(face, location);
    if (mesh.IsNull()) return false;
    double largest = -1;
    gp_Pnt center;
    for (int i = 1; i <= mesh->NbTriangles(); ++i) {
        const auto t = mesh->Triangle(i);
        const auto a = mesh->Node(t(1)), b = mesh->Node(t(2)), c = mesh->Node(t(3));
        const double area = gp_Vec(a, b).Crossed(gp_Vec(a, c)).SquareMagnitude();
        if (area <= largest) continue;
        largest = area;
        center.SetXYZ((a.XYZ() + b.XYZ() + c.XYZ()) / 3);
    }
    return largest >= 0 &&
           std::abs(field.distance(vector(center.Transformed(location.Transformation())))) <= tolerance * 2;
}

void faceMesh(const TopoDS_Face& face, MeshData& mesh) {
    TopLoc_Location location;
    const auto triangles = BRep_Tool::Triangulation(face, location);
    if (triangles.IsNull()) return;
    BRepAdaptor_Surface surface{face};
    const bool reversed = face.Orientation() == TopAbs_REVERSED;
    const auto base = uint32_t(mesh.vertices.size());
    for (int i = 1; i <= triangles->NbNodes(); ++i) {
        const auto uv = triangles->UVNode(i);
        const auto n = surfaceNormal(surface, uv.X(), uv.Y());
        mesh.vertices.push_back({.position = vector(triangles->Node(i).Transformed(location.Transformation())),
                                 .normal = reversed ? n : -n});
    }
    for (int i = 1; i <= triangles->NbTriangles(); ++i) {
        auto t = triangles->Triangle(i);
        if (!reversed) std::swap(t(2), t(3)); // walls face the region, opposite the solid's outward normal
        for (int k = 1; k <= 3; ++k) mesh.indices.push_back(base + uint32_t(t(k) - 1));
    }
}

gp_Dir normalAt(const TopoDS_Edge& edge, const TopoDS_Face& face, double fraction) {
    double first, last;
    const auto curve = BRep_Tool::CurveOnSurface(edge, face, first, last);
    if (curve.IsNull()) throw Error("an edge has no curve on its surface");
    const auto uv = curve->Value(first + fraction * (last - first));
    BRepAdaptor_Surface surface{face};
    gp_Pnt p;
    gp_Vec du, dv;
    surface.D1(uv.X(), uv.Y(), p, du, dv);
    gp_Dir normal{du.Crossed(dv)};
    if (face.Orientation() == TopAbs_REVERSED) normal.Reverse();
    return normal;
}

MeshEdge::Kind edgeKind(const TopoDS_Edge& edge, const TopTools_ListOfShape& faces) {
    if (faces.Extent() != 2) return MeshEdge::Sharp;
    const auto a = TopoDS::Face(faces.First()), b = TopoDS::Face(faces.Last());
    double cosine = 1;
    for (const double t : {0.25, 0.5, 0.75}) cosine = std::min(cosine, normalAt(edge, a, t).Dot(normalAt(edge, b, t)));
    return cosine > 1 - 1e-10 ? MeshEdge::Tangent : MeshEdge::Sharp;
}

std::vector<glm::vec3> edgePoints(const TopoDS_Edge& edge, const TopTools_ListOfShape& faces, double tolerance) {
    // Use exactly the surface's boundary vertices: a line and the depth surface share the same chords.
    if (!faces.IsEmpty()) {
        TopLoc_Location location;
        const auto triangles = BRep_Tool::Triangulation(TopoDS::Face(faces.First()), location);
        if (!triangles.IsNull()) {
            const auto polygon = BRep_Tool::PolygonOnTriangulation(edge, triangles, location);
            if (!polygon.IsNull()) {
                std::vector<glm::vec3> points;
                for (int node : polygon->Nodes())
                    points.push_back(vector(triangles->Node(node).Transformed(location.Transformation())));
                return points;
            }
        }
    }
    BRepAdaptor_Curve curve{edge};
    GCPnts_QuasiUniformDeflection samples{curve, tolerance};
    if (!samples.IsDone()) throw Error("cannot tessellate a geometric edge");
    std::vector<glm::vec3> points;
    for (int i = 1; i <= samples.NbPoints(); ++i) points.push_back(vector(samples.Value(i)));
    return points;
}

void appendCurve(std::span<const glm::vec3> points, MeshEdge::Kind kind, std::vector<MeshEdge>& edges) {
    float along = 0;
    for (size_t i = 1; i < points.size(); ++i) {
        const float next = along + glm::length(points[i] - points[i - 1]);
        if (next > along)
            edges.push_back({.first = points[i - 1], .begin = along, .second = points[i], .end = next, .kind = kind});
        along = next;
    }
}

std::vector<MeshEdge> shapeEdges(const TopoDS_Shape& shape, const Boundaries::Cpu::Geometry& field, double tolerance,
                                 bool clipped) {
    std::vector<MeshEdge> edges;
    TopTools_IndexedDataMapOfShapeListOfShape adjacent;
    TopExp::MapShapesAndAncestors(shape, TopAbs_EDGE, TopAbs_FACE, adjacent);
    for (int i = 1; i <= adjacent.Extent(); ++i) {
        const auto edge = TopoDS::Edge(adjacent.FindKey(i));
        const auto& faces = adjacent.FindFromIndex(i);
        if (BRep_Tool::Degenerated(edge)) continue;
        bool skip = false;
        for (const auto& face : faces)
            skip |= BRep_Tool::IsClosed(edge, TopoDS::Face(face)) ||
                    (clipped && !realFace(TopoDS::Face(face), field, tolerance));
        if (skip) continue;
        const auto points = edgePoints(edge, faces, tolerance);
        appendCurve(points, edgeKind(edge, faces), edges);
    }
    return edges;
}

MeshData triangulate(const TopoDS_Shape& shape, const Boundaries::Cpu::Geometry& field, double tolerance) {
    MeshData result;
    result.edges.emplace();
    if (shape.IsNull()) return result;
    BRepMesh_IncrementalMesh tessellation{shape, tolerance, false, 0.25, false};
    if (!tessellation.IsDone()) throw Error("cannot triangulate the boundary surfaces");
    for (TopExp_Explorer faces{shape, TopAbs_FACE}; faces.More(); faces.Next()) {
        const auto face = TopoDS::Face(faces.Current());
        if (realFace(face, field, tolerance)) faceMesh(face, result);
    }
    result.edges = shapeEdges(shape, field, tolerance, true);
    return result;
}

void clipCurve(const MeshEdge& edge, const Boundaries::Cpu::Geometry& field, const Boundaries::Space& space,
               double tolerance, std::vector<MeshEdge>& result) {
    const double length = glm::length(edge.second - edge.first);
    const auto count = std::max(1u, uint32_t(std::ceil(length / (2 * tolerance))));
    int start = -1;
    for (uint32_t i = 0; i <= count; ++i) {
        const auto p = glm::mix(edge.first, edge.second, (float(i) + 0.5f) / float(count));
        const bool inside = glm::all(glm::greaterThanEqual(p, space.origin() - float(tolerance))) &&
                            glm::all(glm::lessThanEqual(p, space.origin() + space.size() + float(tolerance)));
        const bool visible = i < count && inside && std::abs(field.distance(p)) <= tolerance * 2;
        if (visible && start < 0) start = int(i);
        if (visible || start < 0) continue;
        const float a = float(start) / float(count), b = float(i) / float(count);
        auto clipped = edge;
        clipped.first = glm::mix(edge.first, edge.second, a);
        clipped.second = glm::mix(edge.first, edge.second, b);
        clipped.begin = std::lerp(edge.begin, edge.end, a);
        clipped.end = std::lerp(edge.begin, edge.end, b);
        result.push_back(clipped);
        start = -1;
    }
}
}

std::optional<MeshData> mesh(const Boundaries::Program& program, const Boundaries::Space& space, double tolerance) {
    try {
        const Program expression{program, space};
        const auto shape = expression.solid();
        if (!shape) return {};
        return triangulate(*shape, Boundaries::Cpu::Geometry{program}, tolerance);
    } catch (const Standard_Failure& error) { throw Error("Open CASCADE: {}", error.GetMessageString()); }
}

std::vector<MeshEdge> curves(const Boundaries::Program& program, const Boundaries::Space& space, double tolerance) {
    try {
        const Boundaries::Cpu::Geometry field{program};
        std::vector<MeshEdge> result;
        for (const auto& source : Program{program, space}.curves()) {
            if (source.shape.IsNull() && !source.implicit) continue;
            const auto candidates = source.implicit ? implicitCurves(*source.implicit, space, tolerance)
                                                    : shapeEdges(source.shape, field, tolerance, false);
            for (auto edge : candidates) {
                if (source.tangent) edge.kind = MeshEdge::Tangent;
                clipCurve(edge, field, space, tolerance, result);
            }
        }
        return curveGraph(std::move(result), tolerance * 4);
    } catch (const Standard_Failure& error) { throw Error("Open CASCADE: {}", error.GetMessageString()); }
}
}
