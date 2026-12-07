#include "BrepPrimitives.hpp"

#include <algorithm>
#include <cmath>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeHalfSpace.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <GC_MakeArcOfCircle.hxx>
#include <BRep_Tool.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopoDS.hxx>
#include <gp_Pln.hxx>
#include <lattice-tools/Exception.hpp>

namespace Brep {
namespace {
using Error = Lattice::Exception<Boundaries::Program>;

gp_Pnt point(glm::vec3 p) { return {p.x, p.y, p.z}; }
TopoDS_Shape capsule(const Boundaries::Instruction&, double level);

TopoDS_Shape joined(const TopoDS_Shape& a, const TopoDS_Shape& b) {
    BRepAlgoAPI_Fuse operation{a, b};
    if (!operation.IsDone()) throw Error("cannot join the primitive's patches");
    operation.SimplifyResult(true, true);
    return operation.Shape();
}

TopoDS_Shape segmentBody(glm::vec3 a, glm::vec3 b, double radius) {
    Boundaries::Instruction segment;
    segment.params[0] = glm::vec4(a, 0);
    segment.params[1] = glm::vec4(b, radius);
    return capsule(segment, 0);
}

TopoDS_Shape flatBox(glm::vec3 half, double radius) {
    const int flat = half.x == 0 ? 0 : half.y == 0 ? 1 : 2;
    const int u = (flat + 1) % 3, v = (flat + 2) % 3;
    auto expanded = half;
    expanded[flat] = radius;
    auto shape = BRepPrimAPI_MakeBox(point(-expanded), point(expanded)).Shape();
    for (const int axis : {u, v}) {
        const int other = axis == u ? v : u;
        for (const float sign : {-1.0f, 1.0f}) {
            glm::vec3 a{0}, b{0};
            a[axis] = -half[axis];
            b[axis] = half[axis];
            a[other] = b[other] = sign * half[other];
            shape = joined(shape, segmentBody(a, b, radius));
        }
    }
    return shape;
}

TopoDS_Shape collapsedBox(glm::vec3 half, double radius) {
    const int dimensions = int(half.x > 0) + int(half.y > 0) + int(half.z > 0);
    if (dimensions == 0) return BRepPrimAPI_MakeSphere(radius).Shape();
    if (dimensions == 1) return segmentBody(-half, half, radius);
    return flatBox(half, radius);
}

TopoDS_Shape fillet(const TopoDS_Shape& shape, double radius) {
    if (radius <= 0) return shape;
    BRepFilletAPI_MakeFillet builder{shape};
    TopTools_IndexedDataMapOfShapeListOfShape adjacent;
    TopExp::MapShapesAndAncestors(shape, TopAbs_EDGE, TopAbs_FACE, adjacent);
    for (int i = 1; i <= adjacent.Extent(); ++i) {
        const auto edge = TopoDS::Edge(adjacent.FindKey(i));
        bool seam = false;
        for (const auto& face : adjacent.FindFromIndex(i)) seam |= BRep_Tool::IsClosed(edge, TopoDS::Face(face));
        if (!seam && !BRep_Tool::Degenerated(edge)) builder.Add(radius, edge);
    }
    builder.Build();
    if (!builder.IsDone()) throw Error("cannot construct the rounded primitive");
    return builder.Shape();
}

TopoDS_Shape boxPrimitive(glm::vec3 half, double level) {
    if (level > 0 && std::min({half.x, half.y, half.z}) == 0) return collapsedBox(half, level);
    half += float(level);
    if (std::min({half.x, half.y, half.z}) <= 0) return {};
    const auto shape = BRepPrimAPI_MakeBox(point(-half), point(half)).Shape();
    return fillet(shape, std::max(0.0, level));
}

TopoDS_Shape capsule(const Boundaries::Instruction& i, double level) {
    const glm::vec3 a{i.params[0]}, b{i.params[1]};
    const double radius = i.params[1].w + level, length = glm::length(b - a);
    if (radius <= 0) return {};
    const auto first = BRepPrimAPI_MakeSphere(point(a), radius).Shape();
    if (length < 1e-10) return first;
    const gp_Ax2 axis{point(a), gp_Dir{b.x - a.x, b.y - a.y, b.z - a.z}};
    const auto body = BRepPrimAPI_MakeCylinder(axis, radius, length).Shape();
    const auto second = BRepPrimAPI_MakeSphere(point(b), radius).Shape();
    BRepAlgoAPI_Fuse join{body, first};
    BRepAlgoAPI_Fuse finish{join.Shape(), second};
    if (!finish.IsDone()) throw Error("cannot construct the capsule");
    finish.SimplifyResult(true, true);
    return finish.Shape();
}

TopoDS_Shape cylinder(double radius, double half, double level) {
    if (radius + level <= 0 || half + level <= 0) return {};
    const gp_Ax2 axis{gp_Pnt{0, -half - level, 0}, gp_Dir{0, 1, 0}};
    if (level <= 0) return BRepPrimAPI_MakeCylinder(axis, radius + level, 2 * (half + level)).Shape();
    if (radius == 0) return segmentBody({0, -half, 0}, {0, half, 0}, level);
    // Revolve the exact offset profile. Unlike filleting an expanded cylinder, this also handles a zero-height
    // core: both quarter circles meet, leaving no cylindrical strip (the maximum legal rounding of a cylinder).
    const gp_Pnt a{0, -half - level, 0}, b{radius, -half - level, 0}, c{radius + level, -half, 0};
    const gp_Pnt d{radius + level, half, 0}, e{radius, half + level, 0}, f{0, half + level, 0};
    const double diagonal = level / std::sqrt(2.0);
    BRepBuilderAPI_MakeWire wire;
    wire.Add(BRepBuilderAPI_MakeEdge(a, b).Edge());
    wire.Add(BRepBuilderAPI_MakeEdge(GC_MakeArcOfCircle(b, gp_Pnt{radius + diagonal, -half - diagonal, 0}, c).Value())
                 .Edge());
    if (half > 0) wire.Add(BRepBuilderAPI_MakeEdge(c, d).Edge());
    wire.Add(BRepBuilderAPI_MakeEdge(GC_MakeArcOfCircle(d, gp_Pnt{radius + diagonal, half + diagonal, 0}, e).Value())
                 .Edge());
    wire.Add(BRepBuilderAPI_MakeEdge(e, f).Edge());
    wire.Add(BRepBuilderAPI_MakeEdge(f, a).Edge());
    const auto face = BRepBuilderAPI_MakeFace(wire.Wire()).Face();
    return BRepPrimAPI_MakeRevol(face, gp_Ax1{{0, 0, 0}, {0, 1, 0}}).Shape();
}

gp_Trsf transform(const Boundaries::Instruction& i) {
    gp_Trsf result;
    result.SetValues(i.local[0].x, i.local[0].y, i.local[0].z, i.local[0].w, i.local[1].x, i.local[1].y, i.local[1].z,
                     i.local[1].w, i.local[2].x, i.local[2].y, i.local[2].z, i.local[2].w);
    return result.Inverted();
}

TopoDS_Shape localPrimitive(const Boundaries::Instruction& i, double level, double reach) {
    using enum Boundaries::Op;
    const glm::vec4 q = i.params[0];
    switch (i.op) {
    case Sphere: return q.x + level > 0 ? BRepPrimAPI_MakeSphere(q.x + level).Shape() : TopoDS_Shape{};
    case Box: return boxPrimitive(glm::vec3(q), level);
    case Cylinder: return cylinder(q.x, q.y, level);
    case Capsule: return capsule(i, level);
    case HalfSpace: {
        const gp_Dir n{q.x, q.y, q.z};
        const gp_Pnt origin{q.x * (q.w + level), q.y * (q.w + level), q.z * (q.w + level)};
        const auto face = BRepBuilderAPI_MakeFace(gp_Pln{origin, n}).Face();
        return BRepPrimAPI_MakeHalfSpace(face, origin.Translated(-gp_Vec(n))).Solid();
    }
    case InfiniteCylinder: return cylinder(q.x, reach, level);
    default: throw Error("operation {} is not a primitive", uint32_t(i.op));
    }
}
}

TopoDS_Shape primitive(const Boundaries::Instruction& i, double level, const Boundaries::Space& space) {
    const double reach = (glm::length(space.origin()) + glm::length(space.size()) +
                          glm::length(glm::vec3(i.local[0].w, i.local[1].w, i.local[2].w))) *
                             4 / i.scale +
                         1;
    const auto shape = localPrimitive(i, level / i.scale, reach);
    return shape.IsNull() ? shape : BRepBuilderAPI_Transform(shape, transform(i), true).Shape();
}

TopoDS_Shape box(const Boundaries::Space& space) {
    return BRepPrimAPI_MakeBox(point(space.origin()), point(space.origin() + space.size())).Shape();
}
}
