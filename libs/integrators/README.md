# Integrators

Статическая библиотека (`libs/`, цель `Integrators`): реализации `ParticleDynamics::IntegratorAPI` — схема шага вокруг остальной его части (`Lattice::PipelineAPI`: границы, силы).
Подключение: `#include <integrators/Verlet.hpp>`, в xmake — `add_deps("Integrators")`.

| Класс | Схема |
|---|---|
| `Verlet(ParticleStorage&, PipelineAPI& rest)` | скоростной Верле: `predict` → `rest.run()` → `correct`; добавляет колонки прежних сил и удаляет их при уничтожении |
| `KDK(ParticleStorage&, PipelineAPI& rest)` | kick-drift-kick: та же траектория, без колонок прежних сил |

Пакет ставит интегратор реализацией слота, например ClassicMD:

```cpp
constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<ParticleDynamics::IntegratorAPI, composeIntegrator<Integrators::Verlet>>("Verlet"),
    Lattice::implementation<ParticleDynamics::IntegratorAPI, composeIntegrator<Integrators::KDK>>("KDK"),
};
```

```sh
xmake build Integrators.tests && xmake run Integrators.tests
```
