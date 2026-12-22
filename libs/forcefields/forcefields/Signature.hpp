#pragma once

#include <boundaries/SpaceBox.hpp>
#include <compute/Access.hpp>
#include <data/Uniform.hpp>
#include <particledynamics/Fields.hpp>

#include "LennardJones.hpp"

namespace ForceFields {

static_assert(sizeof(LennardJones) == 16 && Data::WgslUniformCompatible<LennardJones>);

/// Леннард-Джонс между всеми частицами перебором: каждая часть видит позиции всех частей
/// и накапливает силы через `Sum<Force>`.
struct Pairs {
    /// Шаг по умолчанию для проверки устойчивости.
    static constexpr float StableStep = 0.002f;
    using Signature = void(const Compute::All<Pos>&, Compute::Sum<Force>, const Boundaries::SpaceBox&,
                           const LennardJones&);
};

} // namespace ForceFields
