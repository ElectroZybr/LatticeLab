#pragma once

#include <particledynamics/ForceField.hpp>
#include <particledynamics/ParticleStorage.hpp>
#include <tasks/Team.hpp>

#include "Pairs.hpp"

namespace ForceFields::Cpu {

/// Lennard-Jones between every two particles (brute force until the neighbour grid): the
/// mobile ones feel all, fixed ones included; periodic axes of the space take the minimum image.
class PairForces final : public ParticleDynamics::ForceField {
public:
    PairForces(ParticleDynamics::ParticleStorage& particles, const Boundaries::Space& space, const Tasks::Team& team)
        : particles_(particles), space_(space), team_(team) {}

    LennardJones potential{.epsilon = 1.0f, .sigma = 0.2f, .cutoff = 0.5f};
    /// The step these defaults keep the energy at (ClassicMD.tests): the repulsion is steep.
    static constexpr float StableStep = 0.002f;

    Parallel::StageAccess access() const override {
        return {.reads = Parallel::columns<Pos::X, Pos::Y, Pos::Z>(),
                .writes = Parallel::columns<Force::X, Force::Y, Force::Z>()};
    }

    void run() override {
        const Positions positions{particles_.span<Pos::X>(), particles_.span<Pos::Y>(), particles_.span<Pos::Z>()};
        const Forces forces{particles_.span<Force::X>(), particles_.span<Force::Y>(), particles_.span<Force::Z>()};
        // A row is one particle against all of them.
        team_.forRows(particles_.mobileCount(), particles_.size(), [&](size_t begin, size_t end) {
            addPairForces(potential, space_, positions, forces, begin, end);
        });
    }

private:
    ParticleDynamics::ParticleStorage& particles_;
    const Boundaries::Space& space_;
    const Tasks::Team& team_;
};

}
