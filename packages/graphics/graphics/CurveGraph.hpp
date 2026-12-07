#pragma once

#include "MeshData.hpp"

// Weld curve endpoints within the numerical tolerance, remove duplicate segments and continue their dash parameter
// along each connected chain. Used only by the implicit intersection path; B-rep curves already share topology.
std::vector<MeshEdge> curveGraph(std::vector<MeshEdge>, double tolerance);
