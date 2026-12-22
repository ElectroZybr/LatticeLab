#pragma once

#include <algorithm>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

#include <compute/Runtime.hpp>
#include <data/Array.hpp>

#include "Domain.hpp"
#include "Laws.hpp"
#include "Materials.hpp"

namespace Boundaries {

/// Глубина стека программы геометрии на GPU (`GEOMETRY_DEPTH` в `Geometry.wgsl`).
constexpr uint32_t MaxGeometryDepth = 16;

/// What the walls of a domain do: the materials of its surfaces. Data, not a stage —
/// `sync(code, materials, rt)` publishes new versions to `Data::Array` only when the domain or law changes.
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

    bool sync(Data::Array<Geometry::Instruction>& code, Data::Array<Material>& materials, Compute::Runtime& rt) {
        using Error = Lattice::Exception<WallLaws>;
        const Material mat = material();
        if (synced_ && syncedCode_ == code.id() && syncedMaterials_ == materials.id() &&
            syncedVersion_ == domain_.version() && syncedMaterial_ == mat)
            return false;

        const auto& program = domain_.geometry().program();
        if (program.code.empty()) throw Error("geometry program is empty");
        if (program.depth > MaxGeometryDepth)
            throw Error("geometry needs a stack of {}, max supported is {}", program.depth, MaxGeometryDepth);
        (void)checkMaterials(program, std::span(&mat, 1));

        auto& hostExec = rt.hostExecutor();
        auto& hostMem = hostExec.memory();
        const auto publishArray = [&]<class T>(Data::Array<T>& array, std::span<const T> values) {
            if (array.size() != values.size()) array.relayout(values.size());
            auto write = array.write(hostMem);
            if (!write) {
                rt.serveAll();
                write = array.write(hostMem);
            }
            if (!write) throw Error("no free buffer to sync WallLaws");
            hostExec.writeBytes(*write, std::as_bytes(values));
            array.publish(std::move(*write));
        };
        publishArray(code, std::span(program.code));
        publishArray(materials, std::span(&mat, 1));

        synced_ = true;
        syncedCode_ = code.id();
        syncedMaterials_ = materials.id();
        syncedVersion_ = domain_.version();
        syncedMaterial_ = mat;
        return true;
    }

    const Domain& domain() const noexcept { return domain_; }

    Material material() const {
        if (law == "soft") return Laws::Soft::make(stiffness, range, exponent);
        if (law == "open") return Laws::Open::make();
        return Laws::Hard::make(restitution);
    }

private:
    const Domain& domain_;
    bool synced_ = false;
    uint64_t syncedCode_ = 0;
    uint64_t syncedMaterials_ = 0;
    uint64_t syncedVersion_ = 0;
    Material syncedMaterial_{};
};

} // namespace Boundaries
