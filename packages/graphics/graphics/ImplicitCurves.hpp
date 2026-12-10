#pragma once

#include <geometry/Program.hpp>
#include <geometry/Space.hpp>
#include "MeshData.hpp"

struct ImplicitIntersection {
    Geometry::Program first, second;
    double firstLevel = 0, secondLevel = 0;
};

// Intersection of two level surfaces. Adaptive subdivision bounds both fields; a tetrahedron intersects the two
// local linear fields, and Newton refinement returns its endpoints to the original formulas. No face labels.
std::vector<MeshEdge> implicitCurves(const ImplicitIntersection&, const Geometry::Space&, double tolerance);
