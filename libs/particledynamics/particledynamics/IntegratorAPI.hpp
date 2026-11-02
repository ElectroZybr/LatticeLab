#pragma once

#include <cstddef>

namespace ParticleDynamics {

/// Схема шага (Verlet, KDK, термостаты): её половины — стадии-дети её узла по порядку; первые
/// `before()` идут до остальных стадий шага, прочие — после. Смена схемы не трогает остальное.
struct IntegratorAPI {
    virtual ~IntegratorAPI() = default;
    virtual size_t before() const = 0;
};

}
