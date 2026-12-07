#pragma once

namespace ParticleDynamics {

/// Схема шага (Verlet, KDK, термостаты) — обёртка вокруг тела шага: её стадии и место тела
/// (`Parallel::Body`) — дети её узла по порядку. Смена схемы не трогает тело.
struct IntegratorAPI { virtual ~IntegratorAPI() = default; };

}
