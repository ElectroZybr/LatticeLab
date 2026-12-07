#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

/// A vertex of a mesh: a GPU record (WGSL `Vertex` in Mesh.wgsl reads two vec4).
struct MeshVertex {
    glm::vec3 position;
    float pad0 = 0.0f;
    glm::vec3 normal;
    float pad1 = 0.0f;
};

static_assert(sizeof(MeshVertex) == 32, "MeshVertex is a GPU record: keep it 32 bytes");

/// A geometric line segment (WGSL `Edge`): positions, distance along its curve and its class. Mesh edges use the
/// cosine between adjacent faces and the display's crease angle; topological curves are explicitly Sharp or Tangent.
/// A curve's distances continue through its segments, so dashes do not restart at tessellation vertices.
struct MeshEdge {
    enum Kind : uint32_t { Mesh, Sharp, Tangent };
    glm::vec3 first;
    float begin = 0;
    glm::vec3 second;
    float end = 0;
    float cosine = -1;
    Kind kind = Mesh;
    uint32_t pad[2] = {};
};

static_assert(sizeof(MeshEdge) == 48, "MeshEdge is a GPU record: keep it 48 bytes");

/// A triangle mesh on the host: three indices per triangle, counter-clockwise seen from
/// the side the normals point to.
struct MeshData {
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t> indices;
    /// Present: these are the complete geometric edges, including an empty list for a smooth closed surface.
    /// Absent: derive angular edges from the triangles (ordinary imported/generated triangle meshes).
    std::optional<std::vector<MeshEdge>> edges;

    size_t triangles() const noexcept { return indices.size() / 3; }
};

/// Every edge once, its sides found by position: faces with vertices of their own (flat
/// shading) still meet. An edge of more than two faces keeps the first two.
std::vector<MeshEdge> meshEdges(const MeshData& mesh);
