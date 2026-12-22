#pragma once

#include <compute/Access.hpp>
#include <particledynamics/Fields.hpp>

#include "StepParams.hpp"

namespace Integrators {

/// Силы, с которыми начался шаг: версия поля `Force` на входе в функцию.
using PrevForce = Compute::Initial<Force>;

/// Verlet, первая половина: новые позиции из скоростей и сил начала шага (2 прохода без CoW).
struct VerletPredict {
    using Signature = void(const Pos&, Compute::Write<Pos>, const Vel&, const PrevForce&, const InvMass&,
                           const StepParams&);
};

/// Verlet, вторая половина: обновление скоростей in-place по силам начала и конца шага.
struct VerletCorrect {
    using Signature = void(Vel&, const Force&, const PrevForce&, const InvMass&, const StepParams&);
};

} // namespace Integrators
