#pragma once

#include <string>

#include <boundaries/ParticleLayout.hpp>
#include <data/SoA.hpp>
#include <particledynamics/BoundaryCondition.hpp>
#include <particledynamics/ParticleStorage.hpp>
#include <tasks/Team.hpp>

#include "Wrap.hpp"

namespace Boundaries::Cpu {

/// Columns of the particle storage the boundaries read and write.
inline ParticleLayout particleLayout() {
    const auto name = [](auto tag) { return std::string(Data::columnName<decltype(tag)>()); };
    return {name(Pos::X{}), name(Pos::Y{}),   name(Pos::Z{}),   name(Vel::X{}),  name(Vel::Y{}),
            name(Vel::Z{}), name(Force::X{}), name(Force::Y{}), name(Force::Z{})};
}

/// Positions of the mobile particles wrapped into the box along its periodic axes.
class PeriodicWrap final : public ParticleDynamics::BoundaryCondition {
public:
    PeriodicWrap(ParticleDynamics::ParticleStorage& particles, const Space& space, const Tasks::Team& team)
        : particles_(particles), space_(space), team_(team), layout_(particleLayout()) {}

    Parallel::StageAccess access() const override {
        return {.reads = Parallel::columns<Pos::X, Pos::Y, Pos::Z>(),
                .writes = Parallel::columns<Pos::X, Pos::Y, Pos::Z>()};
    }

    void run() override {
        team_.forRows(particles_.mobileCount(),
                      [&](size_t begin, size_t end) { wrapPositions(space_, particles_, layout_, begin, end); });
    }

private:
    ParticleDynamics::ParticleStorage& particles_;
    const Space& space_;
    const Tasks::Team& team_;
    ParticleLayout layout_;
};

}
