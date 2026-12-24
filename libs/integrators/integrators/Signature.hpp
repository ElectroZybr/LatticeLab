#pragma once

#include <compute/Access.hpp>
#include <data/Uniform.hpp>
#include <particledynamics/Fields.hpp>

namespace Integrators {

/// Параметры шага интегратора.
struct StepParams { float dt = 0.01f; };
static_assert(Data::WgslUniformCompatible<StepParams>);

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

/// KDK, первая половина: полтолчка in-place и дрейф в новые позиции (2 прохода без CoW).
struct KdkKickDrift {
    using Signature = void(const Pos&, Compute::Write<Pos>, Vel&, const Force&, const InvMass&, const StepParams&);
};

/// KDK, вторая половина: полтолчка in-place по новым силам.
struct KdkKick { using Signature = void(Vel&, const Force&, const InvMass&, const StepParams&); };

/// Заполнение поатомного поля `InvMass` из справочника масс типов частиц `ElementMass`.
struct SyncInvMass { using Signature = void(const DataId&, const ElementMass&, Compute::Write<InvMass>); };

} // namespace Integrators
