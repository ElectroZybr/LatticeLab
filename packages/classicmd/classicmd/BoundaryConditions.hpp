#pragma once

#include <boundariescpu/Wrap.hpp>
#include <particledynamics/BoundaryCondition.hpp>
#include <particledynamics/ParticleStorage.hpp>

#include "Domain.hpp"
#include "WallLaws.hpp"

namespace ClassicMD {

/// Positions wrapped into the box along its periodic axes.
class PeriodicWrap final : public ParticleDynamics::BoundaryCondition {
public:
    PeriodicWrap(ParticleDynamics::ParticleStorage& atoms, const Domain& domain)
        : atoms_(atoms), domain_(domain), layout_(particleLayout()) {}

    void run() override { Boundaries::Cpu::wrapPositions(domain_.space(), atoms_, layout_, atoms_.mobileCount()); }

private:
    ParticleDynamics::ParticleStorage& atoms_;
    const Domain& domain_;
    Boundaries::ParticleLayout layout_;
};

/// Atoms in a hard wall are moved back onto its surface, their normal velocity reflected.
class HardWalls final : public ParticleDynamics::BoundaryCondition {
public:
    HardWalls(ParticleDynamics::ParticleStorage& atoms, WallLaws& laws) : atoms_(atoms), laws_(laws) {}

    void run() override { laws_.walls().constrain(atoms_, atoms_.mobileCount()); }

private:
    ParticleDynamics::ParticleStorage& atoms_;
    WallLaws& laws_;
};

}
