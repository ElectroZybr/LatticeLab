#include "Pairs.hpp"

namespace ForceFields::Cpu {

double addPairForces(const LennardJones& potential, const Boundaries::Space& space, Positions positions, Forces forces,
                     size_t begin, size_t end) {
    const size_t count = positions.x.size();
    // The minimum image inline: zero period along an axis that does not repeat.
    const glm::vec3 period = glm::vec3(space.periodic()) * space.size();
    const glm::vec3 inverse = glm::vec3(space.periodic()) * space.inverseSize();
    const bool periodic = glm::any(space.periodic());
    double energy = 0.0;
    for (size_t i = begin; i < end; ++i) {
        const glm::vec3 at{positions.x[i], positions.y[i], positions.z[i]};
        glm::vec3 force{0.0f};
        float own = 0.0f;
        for (size_t j = 0; j < count; ++j) {
            if (j == i) continue;
            glm::vec3 delta = at - glm::vec3{positions.x[j], positions.y[j], positions.z[j]};
            if (periodic) delta -= period * glm::round(delta * inverse);
            const auto pair = potential.pair(glm::dot(delta, delta));
            force += pair.forceOverR * delta;
            own += pair.energy;
        }
        forces.x[i] += force.x;
        forces.y[i] += force.y;
        forces.z[i] += force.z;
        energy += 0.5 * own;
    }
    return energy;
}

}
