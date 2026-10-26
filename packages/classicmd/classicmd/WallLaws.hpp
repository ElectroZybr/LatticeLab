#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <boundaries/Laws.hpp>
#include <boundaries/ParticleLayout.hpp>
#include <boundariescpu/Walls.hpp>
#include <particledynamics/ParticleStorage.hpp>

#include "Domain.hpp"

namespace ClassicMD {

/// Columns of the particle storage the boundaries read and write.
inline Boundaries::ParticleLayout particleLayout() {
    const auto name = [](auto tag) { return std::string(StdData::columnName<decltype(tag)>()); };
    return {name(Pos::X{}), name(Pos::Y{}),   name(Pos::Z{}),   name(Vel::X{}),  name(Vel::Y{}),
            name(Vel::Z{}), name(Force::X{}), name(Force::Y{}), name(Force::Z{})};
}

/// What the walls of a domain do: the materials of its surfaces. Data, not a stage — the
/// stages that act at the walls (HardWalls, SoftWalls) read them. walls() follows the
/// domain: a new shape or box, or new laws, rebuild it on the next use.
class WallLaws final {
public:
    explicit WallLaws(const Domain& domain) : domain_(domain) {}

    /// Normal velocity kept by a hard wall: 1 — elastic, 0 — the atom stops at the wall.
    float restitution = 1.0f;

    void setRestitution(float value) {
        restitution = value;
        walls_.reset();
    }

    const Boundaries::Cpu::Walls& walls() {
        if (!walls_ || built_ != domain_.version()) {
            walls_.emplace(domain_.geometry(), particleLayout(),
                           std::vector<Boundaries::Material>{Boundaries::Laws::Hard::make(restitution)});
            built_ = domain_.version();
        }
        return *walls_;
    }

private:
    const Domain& domain_;
    std::optional<Boundaries::Cpu::Walls> walls_;
    uint64_t built_ = 0;
};

}
