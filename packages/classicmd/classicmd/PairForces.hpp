#pragma once

#include <forcefieldscpu/Pairs.hpp>
#include <particledynamics/ForceField.hpp>
#include <particledynamics/ParticleStorage.hpp>
#include <tasks/Team.hpp>

#include "Domain.hpp"

namespace ClassicMD {

/// Lennard-Jones between every two atoms (brute force until the neighbour grid): the mobile
/// ones feel all, fixed ones included; periodic axes of the space take the minimum image.
class PairForces final : public ParticleDynamics::ForceField {
public:
    PairForces(ParticleDynamics::ParticleStorage& atoms, const Domain& domain, const Tasks::Team& team)
        : atoms_(atoms), domain_(domain), team_(team) {}

    ForceFields::LennardJones potential{.epsilon = 1.0f, .sigma = 0.2f, .cutoff = 0.5f};
    /// The step these defaults keep the energy at (ClassicMD.tests): the repulsion is steep.
    static constexpr float StableStep = 0.002f;

    void run() override {
        const ForceFields::Cpu::Positions positions{atoms_.span<Pos::X>(), atoms_.span<Pos::Y>(),
                                                    atoms_.span<Pos::Z>()};
        const ForceFields::Cpu::Forces forces{atoms_.span<Force::X>(), atoms_.span<Force::Y>(),
                                              atoms_.span<Force::Z>()};
        // A row is one atom against all of them.
        team_.forRows(atoms_.mobileCount(), atoms_.size(), [&](size_t begin, size_t end) {
            ForceFields::Cpu::addPairForces(potential, domain_.space(), positions, forces, begin, end);
        });
    }

private:
    ParticleDynamics::ParticleStorage& atoms_;
    const Domain& domain_;
    const Tasks::Team& team_;
};

}
