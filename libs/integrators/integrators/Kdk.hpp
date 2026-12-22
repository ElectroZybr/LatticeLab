#pragma once

#include <compute/Access.hpp>
#include <particledynamics/Fields.hpp>

#include "StepParams.hpp"

namespace Integrators {

/// KDK, первая половина: полтолчка in-place и дрейф в новые позиции (2 прохода без CoW).
struct KdkKickDrift {
    using Signature = void(const Pos&, Compute::Write<Pos>, Vel&, const Force&, const InvMass&, const StepParams&);
};

/// KDK, вторая половина: полтолчка in-place по новым силам.
struct KdkKick { using Signature = void(Vel&, const Force&, const InvMass&, const StepParams&); };

} // namespace Integrators
