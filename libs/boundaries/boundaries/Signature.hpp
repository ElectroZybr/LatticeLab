#pragma once

#include <compute/Access.hpp>
#include <data/Array.hpp>
#include <geometry/Program.hpp>
#include <particledynamics/Fields.hpp>

#include "Laws.hpp"
#include "SpaceBox.hpp"

namespace Boundaries {

/// Заворот позиций в коробку по периодическим осям (in-place).
struct Wrap { using Signature = void(Pos&, const SpaceBox&); };

/// Жёсткие стенки: частица в стенке возвращается на поверхность, нормальная скорость отражается (in-place).
struct WallConstraint {
    using Signature = void(Pos&, Vel&, const Data::Array<Geometry::Instruction>&, const Data::Array<Material>&);
};

/// Мягкие стенки: сила отталкивающего слоя у поверхности накапливается через `Sum<Force>`.
struct WallForce {
    using Signature = void(const Pos&, Compute::Sum<Force>, const Data::Array<Geometry::Instruction>&,
                           const Data::Array<Material>&);
};

} // namespace Boundaries
