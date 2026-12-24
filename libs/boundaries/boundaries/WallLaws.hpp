#pragma once

#include <algorithm>
#include <expected>
#include <span>
#include <string>

#include <compute/ComputeAPI.hpp>
#include <data/Array.hpp>

#include "Domain.hpp"
#include "Laws.hpp"
#include "Materials.hpp"
#include "Signature.hpp"

namespace Boundaries {

/// Законы стенок сосуда: публикует `Data::Array<Material>` без доступа к `Compute::Runtime`
/// и отдаёт чистую `Compute::Function` (`wrap`, `walls`, `wall_force`) как `Compute::FunctionSourceAPI`.
class WallLaws final : public Compute::FunctionSourceAPI {
public:
    static constexpr const char* LawNames[] = {"hard", "soft", "open"};

    explicit WallLaws(Domain& domain) : domain_(domain) { publishMaterial(); }
    ~WallLaws() override { materials_.close(); }
    WallLaws(const WallLaws&) = delete;
    WallLaws& operator=(const WallLaws&) = delete;

    std::string law = "hard";
    float restitution = 1.0f;
    float stiffness = 100.0f;
    float range = 0.2f;
    float exponent = 2.0f;

    std::expected<void, std::string> setLaw(const std::string& value) {
        if (std::ranges::find(LawNames, value) == std::end(LawNames))
            return std::unexpected("unknown law '" + value + "'");
        law = value;
        publishMaterial();
        return {};
    }
    void setRestitution(float v) {
        restitution = v;
        publishMaterial();
    }
    void setStiffness(float v) {
        stiffness = v;
        publishMaterial();
    }
    void setRange(float v) {
        range = v;
        publishMaterial();
    }
    void setExponent(float v) {
        exponent = v;
        publishMaterial();
    }

    Material material() const noexcept {
        if (law == "soft") return Laws::Soft::make(stiffness, range, exponent);
        if (law == "open") return Laws::Open::make();
        return Laws::Hard::make(restitution);
    }

    Domain& domain() noexcept { return domain_; }
    const Domain& domain() const noexcept { return domain_; }
    Data::Array<Material>& materials() noexcept { return materials_; }

    Compute::Function function() override {
        Compute::Function f;
        f.bind(domain_.spaceBox());
        const auto p = domain_.space().periodic();
        if (p.x || p.y || p.z) f.add(Compute::fn<Wrap>("wrap"));
        if (law == "hard") f.add(Compute::fn<WallConstraint>("walls")).bind(domain_.code()).bind(materials_);
        if (law == "soft") f.add(Compute::fn<WallForce>("wall_force")).bind(domain_.code()).bind(materials_);
        return f;
    }

private:
    void publishMaterial() {
        const Material m = material();
        materials_.set(std::span(&m, 1));
    }

    Domain& domain_;
    Data::Array<Material> materials_{1};
};

} // namespace Boundaries
