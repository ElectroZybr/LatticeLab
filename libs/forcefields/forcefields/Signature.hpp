#pragma once

#include <boundaries/SpaceBox.hpp>
#include <compute/Access.hpp>
#include <data/Uniform.hpp>
#include <particledynamics/Fields.hpp>

#include "LennardJones.hpp"

namespace ForceFields {

static_assert(sizeof(LjParams) == 16 && Data::WgslUniformCompatible<LjParams>);
static_assert(sizeof(LjConfig) == 16 && Data::WgslUniformCompatible<LjConfig>);
static_assert(sizeof(LjPair) == 16 && Data::WgslUniformCompatible<LjPair>);

/// Предвычисление матрицы смешения Лоренца — Бертло `LjMixTable` из справочника `ElementLj`.
struct MixLj { using Signature = void(const ElementLj&, const LjConfig&, Compute::Write<LjMixTable>); };

/// Леннард-Джонс между всеми частицами перебором с предвычисленной матрицей смешений `LjMixTable`:
/// каждая часть видит позиции и типы всех частей и накапливает силы через `Sum<Force>`.
struct LennardJones {
    /// Шаг по умолчанию для проверки устойчивости (в Ångström при σ ≈ 2 Å).
    static constexpr float StableStep = 0.02f;
    using Signature = void(const Compute::All<Pos>&, const Compute::All<DataId>&, Compute::Sum<Force>,
                           const Boundaries::SpaceBox&, const LjMixTable&);
};

} // namespace ForceFields
