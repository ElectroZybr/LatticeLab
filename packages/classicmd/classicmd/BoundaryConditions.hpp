#pragma once

#include <boundariescpu/Wrap.hpp>
#include <particledynamics/BoundaryCondition.hpp>
#include <particledynamics/ParticleStorage.hpp>
#include <tasks/Team.hpp>

#include "Domain.hpp"
#include "WallLaws.hpp"

namespace ClassicMD {

/// Positions wrapped into the box along its periodic axes.
class PeriodicWrap final : public ParticleDynamics::BoundaryCondition {
public:
    PeriodicWrap(ParticleDynamics::ParticleStorage& atoms, const Domain& domain, const Tasks::Team& team)
        : atoms_(atoms), domain_(domain), team_(team), layout_(particleLayout()) {}

    void run() override {
        team_.forRows(atoms_.mobileCount(), [&](size_t begin, size_t end) {
            Boundaries::Cpu::wrapPositions(domain_.space(), atoms_, layout_, begin, end);
        });
    }

private:
    ParticleDynamics::ParticleStorage& atoms_;
    const Domain& domain_;
    const Tasks::Team& team_;
    Boundaries::ParticleLayout layout_;
};

/// Atoms in a hard wall are moved back onto its surface, their normal velocity reflected.
class HardWalls final : public ParticleDynamics::BoundaryCondition {
public:
    HardWalls(ParticleDynamics::ParticleStorage& atoms, WallLaws& laws, const Tasks::Team& team)
        : atoms_(atoms), laws_(laws), team_(team) {}

    void run() override {
        const auto& walls = laws_.walls();
        team_.forRows(atoms_.mobileCount(), [&](size_t begin, size_t end) { walls.constrain(atoms_, begin, end); });
    }

private:
    ParticleDynamics::ParticleStorage& atoms_;
    WallLaws& laws_;
    const Tasks::Team& team_;
};

}
