#include "Pairs.hpp"

namespace ForceFields::Cpu {

double addPairForces(const LennardJones& potential, const Boundaries::Space& space, Positions positions, Forces forces,
                     size_t begin, size_t end) {
    return addPairForces(potential, space, std::span(&positions, 1), 0, forces, begin, end);
}

double addPairForces(const LennardJones& potential, const Boundaries::Space& space, std::span<const Positions> parts,
                     size_t own, Forces forces, size_t begin, size_t end) {
    const Positions& mine = parts[own];
    // The minimum image inline: zero period along an axis that does not repeat.
    const glm::vec3 period = glm::vec3(space.periodic()) * space.size();
    const glm::vec3 inverse = glm::vec3(space.periodic()) * space.inverseSize();
    const bool periodic = glm::any(space.periodic());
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

}
