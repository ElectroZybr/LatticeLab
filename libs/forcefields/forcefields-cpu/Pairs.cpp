#include "Pairs.hpp"

#include <array>
#include <vector>

namespace ForceFields::Cpu {
namespace {

constexpr size_t kInlineParts = 32;

double addPairForcesImpl(const LennardJones& potential, glm::vec3 period, glm::vec3 inverse, bool periodic,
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

double addPairForces(const LennardJones& potential, const Geometry::Space& space, Positions positions, Forces forces,
                     size_t begin, size_t end) {
    return addPairForces(potential, space, std::span(&positions, 1), 0, forces, begin, end);
}

double addPairForces(const LennardJones& potential, const Geometry::Space& space, std::span<const Positions> parts,
                     size_t own, Forces forces, size_t begin, size_t end) {
    // The minimum image inline: zero period along an axis that does not repeat.
    const glm::vec3 period = glm::vec3(space.periodic()) * space.size();
    const glm::vec3 inverse = glm::vec3(space.periodic()) * space.inverseSize();
    const bool periodic = glm::any(space.periodic());
    return addPairForcesImpl(potential, period, inverse, periodic, parts, own, forces, begin, end);
}

void pairsScalar(Compute::CpuPass& pass, const Compute::All<Data::Cpu::Field<Pos>>& allPos,
                 Compute::Sum<Data::Cpu::Field<Force>> force, const Boundaries::SpaceBox& box,
                 const LennardJones& potential) {
    const size_t begin = pass.begin(), end = pass.end();
    if (begin >= end) return;

    const size_t count = allPos.size();
    std::array<Positions, kInlineParts> inlineParts{};
    std::vector<Positions> heapParts;
    Positions* partsPtr = inlineParts.data();
    if (count > kInlineParts) {
        heapParts.resize(count);
        partsPtr = heapParts.data();
    }
    for (size_t p = 0; p < count; ++p) {
        const auto& pos = allPos[p];
        if (pos.rows() == 0) {
            partsPtr[p] = {};
            continue;
        }
        partsPtr[p] = {pos.column<Pos::X>(), pos.column<Pos::Y>(), pos.column<Pos::Z>()};
    }

    const glm::vec3 mask{float(box.periodic.x != 0u), float(box.periodic.y != 0u), float(box.periodic.z != 0u)};
    const glm::vec3 period = mask * box.size;
    const glm::vec3 inverse = mask * box.inverse;
    const bool periodic = (box.periodic.x | box.periodic.y | box.periodic.z) != 0u;
    const Forces forces{force.column<Force::X>(), force.column<Force::Y>(), force.column<Force::Z>()};
    (void)addPairForcesImpl(potential, period, inverse, periodic, {partsPtr, count}, pass.part(), forces, begin, end);
}

} // namespace ForceFields::Cpu
