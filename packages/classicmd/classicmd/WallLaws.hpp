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
    const auto name = [](auto tag) { return std::string(Data::columnName<decltype(tag)>()); };
    return {name(Pos::X{}), name(Pos::Y{}),   name(Pos::Z{}),   name(Vel::X{}),  name(Vel::Y{}),
            name(Vel::Z{}), name(Force::X{}), name(Force::Y{}), name(Force::Z{})};
}

/// What the walls of a domain do: the materials of its surfaces. Data, not a stage — the
/// stages that act at the walls (HardWalls, SoftWalls) read them. walls() follows the
/// domain: a new shape or box, or new laws, rebuild it on the next use.
class WallLaws final {
public:
    explicit WallLaws(const Domain& domain) : domain_(domain) {}

    /// `hard` — atoms bounce off the surface; `soft` — a repulsive layer pushes them back
    /// before it; `open` — they pass.
    static constexpr const char* LawNames[] = {"hard", "soft", "open"};
    std::string law = "hard";
    /// Hard: normal velocity kept, 1 — elastic, 0 — the atom stops at the wall.
    float restitution = 1.0f;
    /// Soft: U = stiffness / exponent · (range − d)^exponent inside the layer of thickness range.
    float stiffness = 100.0f;
    float range = 0.2f;
    float exponent = 2.0f;

    /// After a change of any law param: walls() builds the walls anew.
    void changed() { walls_.reset(); }

    const Boundaries::Cpu::Walls& walls() {
        if (!walls_ || built_ != domain_.version()) {
            walls_.emplace(domain_.geometry(), particleLayout(), std::vector<Boundaries::Material>{material()});
            built_ = domain_.version();
        }
        return *walls_;
    }

    Boundaries::Material material() const {
        if (law == "soft") return Boundaries::Laws::Soft::make(stiffness, range, exponent);
        if (law == "open") return Boundaries::Laws::Open::make();
        return Boundaries::Laws::Hard::make(restitution);
    }

private:
    const Domain& domain_;
    std::optional<Boundaries::Cpu::Walls> walls_;
    uint64_t built_ = 0;
};

}
