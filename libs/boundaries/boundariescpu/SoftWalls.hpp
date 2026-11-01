#pragma once

#include <particledynamics/ForceField.hpp>
#include <particledynamics/ParticleStorage.hpp>
#include <tasks/Team.hpp>

#include "WallLaws.hpp"

namespace Boundaries::Cpu {

/// The force of soft walls: a repulsive layer at surfaces whose material is Soft.
class SoftWalls final : public ParticleDynamics::ForceField {
public:
    SoftWalls(ParticleDynamics::ParticleStorage& atoms, WallLaws& laws, const Tasks::Team& team)
        : atoms_(atoms), laws_(laws), team_(team) {}

    Parallel::StageAccess access() const override {
        return {.reads = Parallel::columns<Pos::X, Pos::Y, Pos::Z>(),
                .writes = Parallel::columns<Force::X, Force::Y, Force::Z>()};
    }

    void run() override {
        const auto& walls = laws_.walls();
        team_.forRows(atoms_.mobileCount(), [&](size_t begin, size_t end) { walls.addForces(atoms_, begin, end); });
    }

private:
    ParticleDynamics::ParticleStorage& atoms_;
    WallLaws& laws_;
    const Tasks::Team& team_;
};

}
