#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include <boundaries/Laws.hpp>

#include "Domain.hpp"
#include "Walls.hpp"

namespace Boundaries::Cpu {

/// What the walls of a domain do: the materials of its surfaces. Data, not a stage — the
/// stages that act at the walls (WallConstraint, WallForce) read them. walls() follows the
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
        return {};
    }

    const Walls& walls() {
        const Material mat = material();
        if (!walls_ || built_ != domain_.version() || builtMaterial_ != mat) {
            walls_.emplace(domain_.geometry(), std::vector<Material>{mat});
            built_ = domain_.version();
            builtMaterial_ = mat;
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
    const Domain& domain_;
    std::optional<Walls> walls_;
    uint64_t built_ = 0;
    Material builtMaterial_{};
};

}
