#include "Pairs.hpp"

#include <algorithm>
#include <array>
#include <vector>

namespace ForceFields::Cpu {
namespace {

constexpr size_t kInlineParts = 32;

double addPairForcesImpl(const LjParams& potential, glm::vec3 period, glm::vec3 inverse, bool periodic,
                         std::span<const Positions> parts, size_t own, Forces forces, size_t begin, size_t end) {
    const Positions& mine = parts[own];
    double energy = 0.0;
    for (size_t i = begin; i < end; ++i) {
        const glm::vec3 at{mine.x[i], mine.y[i], mine.z[i]};
        glm::vec3 force{0.0f};
        float felt = 0.0f;
        for (size_t part = 0; part < parts.size(); ++part) {
            const Positions& other = parts[part];
            for (size_t j = 0; j < other.x.size(); ++j) {
                if (part == own && j == i) continue;
                glm::vec3 delta = at - glm::vec3{other.x[j], other.y[j], other.z[j]};
                if (periodic) delta -= period * glm::round(delta * inverse);
                const auto pair = potential.pair(glm::dot(delta, delta));
                force += pair.forceOverR * delta;
                felt += pair.energy;
            }
        }
        forces.x[i] += force.x;
        forces.y[i] += force.y;
        forces.z[i] += force.z;
        energy += 0.5 * felt;
    }
    return energy;
}

} // namespace

double addPairForces(const LjParams& potential, const Geometry::Space& space, Positions positions, Forces forces,
                     size_t begin, size_t end) {
    return addPairForces(potential, space, std::span(&positions, 1), 0, forces, begin, end);
}

double addPairForces(const LjParams& potential, const Geometry::Space& space, std::span<const Positions> parts,
                     size_t own, Forces forces, size_t begin, size_t end) {
    // The minimum image inline: zero period along an axis that does not repeat.
    const glm::vec3 period = glm::vec3(space.periodic()) * space.size();
    const glm::vec3 inverse = glm::vec3(space.periodic()) * space.inverseSize();
    const bool periodic = glm::any(space.periodic());
    return addPairForcesImpl(potential, period, inverse, periodic, parts, own, forces, begin, end);
}

void mixLjScalar(Compute::CpuPass&, const Data::Cpu::Field<ElementLj>& elements, const LjConfig& cfg,
                 Compute::Write<Data::Cpu::Tensor<LjPair, 2>> mix) {
    auto& dst = mix.get();
    const uint32_t dim = dst.extent(0);
    std::fill(dst.span().begin(), dst.span().end(), LjPair{});
    const uint32_t n = std::min<uint32_t>(uint32_t(elements.rows()), dim);
    if (n == 0 || cfg.cutoffRatio <= 0.0f) return;
    const auto sigmas = elements.column<ElementLj::Sigma>();
    const auto epsilons = elements.column<ElementLj::Epsilon>();
    for (uint32_t i = 0; i < n; ++i) {
        const float sA = sigmas[i], eA = epsilons[i];
        for (uint32_t j = 0; j < n; ++j)
            dst(i, j) = LjPair::fromSpecies(sA, eA, sigmas[j], epsilons[j], cfg.cutoffRatio);
    }
}

void pairsScalar(Compute::CpuPass& pass, const Compute::All<Data::Cpu::Field<Pos>>& allPos,
                 const Compute::All<Data::Cpu::Field<DataId>>& allIds, Compute::Sum<Data::Cpu::Field<Force>> force,
                 const Boundaries::SpaceBox& box, const Data::Cpu::Tensor<LjPair, 2>& mix) {
    struct PartView {
        std::span<const float> x, y, z;
        std::span<const uint32_t> ids;
    };
    const size_t count = allPos.size();
    std::array<PartView, kInlineParts> inlineParts{};
    std::vector<PartView> heapParts;
    PartView* parts = inlineParts.data();
    if (count > kInlineParts) {
        heapParts.resize(count);
        parts = heapParts.data();
    }
    size_t totalRows = 0;
    for (size_t p = 0; p < count; ++p) {
        const auto& pos = allPos[p];
        const size_t rows = pos.rows();
        if (rows == 0) {
            parts[p] = {};
            continue;
        }
        totalRows += rows;
        parts[p] = {pos.column<Pos::X>(), pos.column<Pos::Y>(), pos.column<Pos::Z>(), allIds[p].column()};
    }

    const size_t own = pass.part();
    const PartView& mine = parts[own];
    const size_t ownRows = mine.x.size();
    if (ownRows == 0 || totalRows == 0) return;

    const glm::vec3 mask{float(box.periodic.x != 0u), float(box.periodic.y != 0u), float(box.periodic.z != 0u)};
    const glm::vec3 period = mask * box.size;
    const glm::vec3 inverse = mask * box.inverse;
    const bool periodic = (box.periodic.x | box.periodic.y | box.periodic.z) != 0u;
    const uint32_t dim = mix.extent(0);
    const LjPair* mixData = mix.data();
    const Forces forces{force.column<Force::X>(), force.column<Force::Y>(), force.column<Force::Z>()};

    // O(N²) работа: стоимость строки пропорциональна `totalRows`, чтобы пул подключал ядра уже с нескольких сотен
    // частиц.
    pass.team().forRows(ownRows, totalRows, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const uint32_t ti = mine.ids[i];
            if (ti >= dim) continue;
            const LjPair* mixRow = mixData + size_t(ti) * dim;
            const glm::vec3 at{mine.x[i], mine.y[i], mine.z[i]};
            glm::vec3 sum{0.0f};
            for (size_t part = 0; part < count; ++part) {
                const PartView& other = parts[part];
                for (size_t j = 0; j < other.x.size(); ++j) {
                    if (part == own && j == i) continue;
                    const uint32_t tj = other.ids[j];
                    if (tj >= dim) continue;
                    const LjPair& pair = mixRow[tj];
                    glm::vec3 delta = at - glm::vec3{other.x[j], other.y[j], other.z[j]};
                    if (periodic) delta -= period * glm::round(delta * inverse);
                    const float r2 = glm::dot(delta, delta);
                    if (!(r2 < pair.cutoff2)) continue;
                    const float s2 = pair.sigma2 / r2, s6 = s2 * s2 * s2;
                    sum += (pair.eps24 * s6 * (2.0f * s6 - 1.0f) / r2) * delta;
                }
            }
            forces.x[i] += sum.x;
            forces.y[i] += sum.y;
            forces.z[i] += sum.z;
        }
    });
}

} // namespace ForceFields::Cpu
