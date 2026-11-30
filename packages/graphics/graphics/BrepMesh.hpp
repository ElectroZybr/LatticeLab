#pragma once

#include <optional>
#include <boundaries/Program.hpp>
#include <boundaries/Space.hpp>
#include "MeshData.hpp"

namespace Brep {
// CPU geometry, without a device or runtime. A smooth union returns no analytic surface; curves() supplies its
// analytic patch boundaries, clipped against the original implicit expression rather than a substitute CAD fillet.
std::optional<MeshData> mesh(const Boundaries::Program&, const Boundaries::Space&, double tolerance);
std::vector<MeshEdge> curves(const Boundaries::Program&, const Boundaries::Space&, double tolerance);
}
