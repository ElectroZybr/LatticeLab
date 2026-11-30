#include "CurveGraph.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <tuple>
#include <glm/geometric.hpp>
#include <glm/gtc/type_precision.hpp>

namespace {
using Key = std::tuple<long long, long long, long long>;
struct Node {
    glm::vec3 position;
    std::vector<size_t> edges;
};
struct Link {
    uint32_t first, second;
    MeshEdge edge;
    bool used = false;
};

class Graph {
public:
    explicit Graph(double tolerance) : tolerance_(tolerance) {}
    void add(MeshEdge edge) {
        const auto a = node(edge.first), b = node(edge.second);
        if (a == b || !unique_.emplace(std::min(a, b), std::max(a, b), edge.kind).second) return;
        nodes_[a].edges.push_back(links_.size());
        nodes_[b].edges.push_back(links_.size());
        links_.push_back({a, b, edge});
    }
    std::vector<MeshEdge> finish() {
        std::vector<MeshEdge> result;
        for (uint32_t i = 0; i < nodes_.size(); ++i)
            if (nodes_[i].edges.size() != 2)
                for (const auto edge : nodes_[i].edges) chain(i, edge, result);
        for (size_t i = 0; i < links_.size(); ++i) chain(links_[i].first, i, result);
        return result;
    }

private:
    std::optional<uint32_t> findNode(Key key, glm::vec3 p) const {
        const auto found = buckets_.find(key);
        if (found == buckets_.end()) return {};
        for (const auto i : found->second)
            if (glm::length(nodes_[i].position - p) <= tolerance_) return i;
        return {};
    }
    uint32_t node(glm::vec3 p) {
        const glm::i64vec3 key = glm::i64vec3(glm::floor(glm::dvec3(p) / tolerance_));
        for (int i = 0; i < 27; ++i)
            if (const auto found = findNode({key.x + i % 3 - 1, key.y + i / 3 % 3 - 1, key.z + i / 9 - 1}, p))
                return *found;
        const auto id = uint32_t(nodes_.size());
        buckets_[{key.x, key.y, key.z}].push_back(id);
        nodes_.push_back({p, {}});
        return id;
    }
    void chain(uint32_t at, size_t index, std::vector<MeshEdge>& result) {
        float along = 0;
        while (!links_[index].used) {
            auto& link = links_[index];
            link.used = true;
            const auto next = link.first == at ? link.second : link.first;
            auto edge = link.edge;
            edge.first = nodes_[at].position;
            edge.second = nodes_[next].position;
            edge.begin = along;
            edge.end = along += glm::length(edge.second - edge.first);
            result.push_back(edge);
            at = next;
            if (nodes_[at].edges.size() != 2) break;
            const auto& edges = nodes_[at].edges;
            index = edges[0] == index ? edges[1] : edges[0];
            if (links_[index].edge.kind != edge.kind) break;
        }
    }
    double tolerance_;
    std::map<Key, std::vector<uint32_t>> buckets_;
    std::set<std::tuple<uint32_t, uint32_t, MeshEdge::Kind>> unique_;
    std::vector<Node> nodes_;
    std::vector<Link> links_;
};
}

std::vector<MeshEdge> curveGraph(std::vector<MeshEdge> edges, double tolerance) {
    Graph graph{tolerance};
    for (const auto& edge : edges) graph.add(edge);
    return graph.finish();
}
