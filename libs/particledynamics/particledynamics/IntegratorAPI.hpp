#pragma once

#include <compute/Function.hpp>

namespace ParticleDynamics {

/// Схема шага (Verlet, KDK, термостаты): строит итоговую `Compute::Function` вокруг тела взаимодействий.
struct IntegratorAPI {
    virtual ~IntegratorAPI() = default;
    virtual float dt() const noexcept = 0;
    virtual Compute::Function buildStep(const Compute::Function& interactions) = 0;
};

} // namespace ParticleDynamics
