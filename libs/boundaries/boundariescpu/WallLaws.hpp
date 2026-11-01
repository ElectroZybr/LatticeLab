#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include <boundaries/Laws.hpp>

#include "Domain.hpp"
#include "PeriodicWrap.hpp"
#include "Walls.hpp"

namespace Boundaries::Cpu {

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

    std::expected<void, std::string> setLaw(const std::string& value) {
        if (std::ranges::find(LawNames, value) == std::end(LawNames))
            return std::unexpected("unknown law '" + value + "'");
        law = value;
        walls_.reset();
        return {};
    }
    void setRestitution(float value) { set(restitution, value); }
    void setStiffness(float value) { set(stiffness, value); }
    void setRange(float value) { set(range, value); }
    void setExponent(float value) { set(exponent, value); }

    const Walls& walls() {
        if (!walls_ || built_ != domain_.version()) {
            walls_.emplace(domain_.geometry(), particleLayout(), std::vector<Material>{material()});
            built_ = domain_.version();
        }
        return *walls_;
    }

    const Domain& domain() const noexcept { return domain_; }

    Material material() const {
        if (law == "soft") return Laws::Soft::make(stiffness, range, exponent);
        if (law == "open") return Laws::Open::make();
        return Laws::Hard::make(restitution);
    }

private:
    /// Новый закон — стенки строятся заново при следующем walls().
    void set(float& field, float value) {
        field = value;
        walls_.reset();
    }

    const Domain& domain_;
    std::optional<Walls> walls_;
    uint64_t built_ = 0;
};

}
