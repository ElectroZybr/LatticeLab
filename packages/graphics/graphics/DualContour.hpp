#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <utility>
#include <span>
#include <vector>

#include <glm/vec3.hpp>

#include <graphics/MeshData.hpp>

/// A box split into cells; samples are taken at the (cells + 1)³ corners, x fastest.
struct SurfaceGrid {
    glm::vec3 origin;
    glm::vec3 cellSize;
    glm::uvec3 cells;

    glm::uvec3 corners() const noexcept { return cells + 1u; }
    size_t sampleCount() const noexcept {
        const auto c = corners();
        return size_t(c.x) * c.y * c.z;
    }
    glm::vec3 corner(glm::uvec3 index) const noexcept { return origin + glm::vec3(index) * cellSize; }
};

/// Distances at the grid corners; > 0 in the region, < 0 in a wall.
template<class Distance>
std::vector<float> sampleGrid(const SurfaceGrid& grid, Distance&& distance) {
    std::vector<float> samples;
    samples.reserve(grid.sampleCount());
    const glm::uvec3 n = grid.corners();
    for (uint32_t z = 0; z < n.z; ++z)
        for (uint32_t y = 0; y < n.y; ++y)
            for (uint32_t x = 0; x < n.x; ++x) samples.push_back(distance(grid.corner({x, y, z})));
    return samples;
}

/// Refinement and placement of dual contouring; the GPU (SdfMesher.wgsl) mirrors them.
namespace DualContour {
/// False-position steps along a crossed grid edge, on the program itself.
constexpr int RefineSteps = 2;
/// The step of the gradient at a crossing, a share of the cell.
constexpr float GradientStep = 0.05f;
/// Directions of the QEF whose eigenvalue is below this share of the largest are left to the mass point: a flat
/// patch keeps its vertex at the middle, an edge slides along itself, only a corner is fixed in all three.
constexpr float Truncate = 0.1f;

/// How far past its cell a vertex may go, in cells: a cell cutting both faces near a sharp edge that passes just
/// outside it has its QEF point there; clamped to the cell, the vertex would leave the surface by up to a third of a
/// cell, half a cell keeps it within a tenth.
constexpr float Reach = 0.5f;

/// The point minimizing Σ (nᵢ · (x − pᵢ))² from the mass point, in the cell's own units; at most Reach past the cell.
glm::vec3 solveQef(std::span<const glm::vec3> points, std::span<const glm::vec3> normals);
/// The two triangles of a quad (counter-clockwise from its face): along the diagonal whose triangles agree better
/// with their vertices' normals — on a sharp edge, the diagonal along it, so the quad does not fold.
std::pair<std::array<uint32_t, 3>, std::array<uint32_t, 3>> splitQuad(const MeshData& mesh,
                                                                      std::array<uint32_t, 4> quad);
}

/// The surface d = 0 by dual contouring: on every crossed grid edge the crossing is refined on `distance` and takes
/// its gradient as the normal; a cell's vertex is where the planes of its crossings meet best (the QEF minimum), so
/// sharp edges and corners stay sharp. A quad per crossed grid edge joins the four cells around it. Faces and normals
/// point into the region (d grows). Edges on the grid border make no faces, so the mesh is open where the surface
/// leaves the grid.
MeshData dualContour(const SurfaceGrid& grid, std::span<const float> samples,
                     const std::function<float(glm::vec3)>& distance);
