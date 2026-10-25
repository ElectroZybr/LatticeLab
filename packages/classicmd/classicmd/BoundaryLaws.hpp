#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <boundaries/Laws.hpp>
#include <boundaries/ParticleLayout.hpp>
#include <boundariescpu/Walls.hpp>
#include <boundariescpu/Wrap.hpp>
#include <particledynamics/ParticleStorage.hpp>

#include "Domain.hpp"

namespace ClassicMD {

/// Columns of the particle storage the boundaries read and write.
inline Boundaries::ParticleLayout particleLayout() {
    const auto name = [](auto tag) { return std::string(StdData::columnName<decltype(tag)>()); };
    return {name(Pos::X{}), name(Pos::Y{}), name(Pos::Z{}), name(Vel::X{}), name(Vel::Y{}), name(Vel::Z{}),
            name(Force::X{}), name(Force::Y{}), name(Force::Z{})};
}

/// What the walls of a domain do to the atoms: constrain() after the positions move
/// (wrap along periodic axes, out of hard walls), addForces() with the other forces.
/// The walls follow the domain: a new shape or box reaches them on the next stage.
class BoundaryLaws final {
public:
    BoundaryLaws(ParticleDynamics::ParticleStorage& atoms, const Domain& domain) : atoms_(atoms), domain_(domain) {}

    /// Normal velocity kept by a hard wall: 1 — elastic, 0 — the atom stops at the wall.
    float restitution = 1.0f;

    void setRestitution(float value) {
        restitution = value;
        walls_.reset();
    }

    void constrain() {
        const size_t mobile = atoms_.mobileCount();
        Boundaries::Cpu::wrapPositions(domain_.space(), atoms_, walls().layout(), mobile);
        walls().constrain(atoms_, mobile);
    }

    void addForces() { walls().addForces(atoms_, atoms_.mobileCount()); }

private:
    const Boundaries::Cpu::Walls& walls() {
        if (!walls_ || built_ != domain_.version()) {
            walls_.emplace(domain_.geometry(), particleLayout(),
                           std::vector<Boundaries::Material>{Boundaries::Laws::Hard::make(restitution)});
            built_ = domain_.version();
        }
        return *walls_;
    }

    ParticleDynamics::ParticleStorage& atoms_;
    const Domain& domain_;
    std::optional<Boundaries::Cpu::Walls> walls_;
    uint64_t built_ = 0;
};

}
