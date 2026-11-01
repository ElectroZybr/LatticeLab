#pragma once

#include <particledynamics/BoundaryCondition.hpp>
#include <particledynamics/ParticleStorage.hpp>
#include <tasks/Team.hpp>

#include "WallLaws.hpp"

namespace Boundaries::Cpu {

/// Atoms in a hard wall are moved back onto its surface, their normal velocity reflected.
class HardWalls final : public ParticleDynamics::BoundaryCondition {
public:
    HardWalls(ParticleDynamics::ParticleStorage& atoms, WallLaws& laws, const Tasks::Team& team)
        : atoms_(atoms), laws_(laws), team_(team) {}

    Parallel::StageAccess access() const override {
        const auto columns = Parallel::columns<Pos::X, Pos::Y, Pos::Z, Vel::X, Vel::Y, Vel::Z>();
        return {.reads = columns, .writes = columns};
    }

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
