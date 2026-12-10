#pragma once

#include <TopoDS_Shape.hxx>
#include <geometry/Program.hpp>
#include <geometry/Space.hpp>

namespace Brep {
// Internal conversion: a primitive's conventional distance <= level, in world coordinates.
TopoDS_Shape primitive(const Geometry::Instruction&, double level, const Geometry::Space&);
TopoDS_Shape box(const Geometry::Space&);
}
