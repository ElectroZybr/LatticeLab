#pragma once

#include <boundaries/Program.hpp>
#include <boundaries/Space.hpp>
#include "MeshData.hpp"

struct ImplicitIntersection {
    Boundaries::Program first, second;
    double firstLevel = 0, secondLevel = 0;
};

// Intersection of two level surfaces. Adaptive subdivision bounds both fields; a tetrahedron intersects the two
// local linear fields, and Newton refinement returns its endpoints to the original formulas. No face labels.
std::vector<MeshEdge> implicitCurves(const ImplicitIntersection&, const Boundaries::Space&, double tolerance);
