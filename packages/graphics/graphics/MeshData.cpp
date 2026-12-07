#include "MeshData.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <utility>

#include <glm/geometric.hpp>

namespace {

std::vector<uint32_t> weldVertices(const MeshData& mesh) {
    std::map<std::tuple<long, long, long>, uint32_t> welded;
    std::vector<uint32_t> weld(mesh.vertices.size());
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const glm::vec3 p = mesh.vertices[i].position * 1e5f;
        weld[i] = welded.try_emplace({std::lround(p.x), std::lround(p.y), std::lround(p.z)}, uint32_t(welded.size()))
                      .first->second;
    }

    return weld;
}

}

std::vector<MeshEdge> meshEdges(const MeshData& mesh) {
    const auto weld = weldVertices(mesh);
    std::map<std::pair<uint32_t, uint32_t>, size_t> index;
    struct Adjacent {
        uint32_t a, b;
        glm::vec3 first;
        std::optional<glm::vec3> second;
    };
    std::vector<Adjacent> adjacent;
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const glm::vec3 a = mesh.vertices[mesh.indices[t]].position;
        const glm::vec3 b = mesh.vertices[mesh.indices[t + 1]].position;
        const glm::vec3 c = mesh.vertices[mesh.indices[t + 2]].position;
        const glm::vec3 cross = glm::cross(b - a, c - a);
        const float length = glm::length(cross);
        const glm::vec4 normal(length > 0.0f ? cross / length : glm::vec3(0.0f), 1.0f);
        for (size_t k = 0; k < 3; ++k) {
            const uint32_t u = mesh.indices[t + k], v = mesh.indices[t + (k + 1) % 3];
            const auto key = std::minmax(weld[u], weld[v]);
            const auto [found, added] = index.try_emplace(key, adjacent.size());
            if (added)
                adjacent.push_back({u, v, glm::vec3(normal), {}});
            else if (!adjacent[found->second].second)
                adjacent[found->second].second = glm::vec3(normal);
        }
    }
    std::vector<MeshEdge> edges;
    for (const auto& e : adjacent) {
        const glm::vec3 a = mesh.vertices[e.a].position, b = mesh.vertices[e.b].position;
        edges.push_back({.first = a,
                         .second = b,
                         .end = glm::length(b - a),
                         .cosine = e.second ? glm::dot(e.first, *e.second) : -1.0f});
    }
    return edges;
}
