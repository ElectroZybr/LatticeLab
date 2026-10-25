#pragma once

#include <particledynamics/ForceField.hpp>
#include <particledynamics/ParticleStorage.hpp>

#include "WallLaws.hpp"

namespace ClassicMD {

/// The force of soft walls: a repulsive layer at surfaces whose material is Soft.
class SoftWalls final : public ParticleDynamics::ForceField {
public:
    SoftWalls(ParticleDynamics::ParticleStorage& atoms, WallLaws& laws) : atoms_(atoms), laws_(laws) {}

    void run() override { laws_.walls().addForces(atoms_, atoms_.mobileCount()); }

private:
    ParticleDynamics::ParticleStorage& atoms_;
    WallLaws& laws_;
};

}
