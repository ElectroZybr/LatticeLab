#pragma once

#include <compute/Function.hpp>

namespace ParticleDynamics {

/// Схема шага (Verlet, KDK, термостаты): строит итоговый `Compute::Flow` вокруг тела взаимодействий.
struct IntegratorAPI {
    virtual ~IntegratorAPI() = default;
    virtual float dt() const noexcept = 0;
    virtual Compute::Flow buildStep(const Compute::Flow& interactions) = 0;
};

} // namespace ParticleDynamics
