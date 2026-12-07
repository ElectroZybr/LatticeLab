#pragma once

#include <TopoDS_Shape.hxx>
#include <boundaries/Program.hpp>
#include <boundaries/Space.hpp>

namespace Brep {
// Internal conversion: a primitive's conventional distance <= level, in world coordinates.
TopoDS_Shape primitive(const Boundaries::Instruction&, double level, const Boundaries::Space&);
TopoDS_Shape box(const Boundaries::Space&);
}
