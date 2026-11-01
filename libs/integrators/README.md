# Integrators

Статическая библиотека (`libs/`, цель `Integrators`): реализации `ParticleDynamics::IntegratorAPI` — схема шага вокруг остальной его части (`Lattice::PipelineAPI`: границы, силы).
Подключение: `#include <integrators/Verlet.hpp>`, в xmake — `add_deps("Integrators")`.

| Класс | Схема |
|---|---|
| `Verlet(ParticleStorage&, PipelineAPI& rest)` | скоростной Верле: `predict` → `rest.run()` → `correct`; добавляет колонки прежних сил и удаляет их при уничтожении |
| `KDK(ParticleStorage&, PipelineAPI& rest)` | kick-drift-kick: та же траектория, без колонок прежних сил |

Половины схем над полями частей (`<integrators/Stages.hpp>`) — модели стадий и ядра CPU для
исполнителя шага ([проект](../../docs/ru/articles/StepRuntime.md#стадии-и-ядра)):

| Модель | Читает → пишет | Ядро |
|---|---|---|
| `VerletPredict` | Pos, Vel, Force, InvMass → Pos, Force (с нуля) | `Cpu::VerletPredict` |
| `VerletCorrect` | Vel, Force, `PrevForce`, InvMass → Vel | `Cpu::VerletCorrect` |
| `KdkKickDrift` | Pos, Vel, Force, InvMass → Pos, Vel, Force (с нуля) | `Cpu::KdkKickDrift` |
| `KdkKick` | Vel, Force, InvMass → Vel | `Cpu::KdkKick` |

`PrevForce` — не хранилище, а прежняя версия поля Force, с которой начался шаг: версии
неизменяемы, обмена колонок и копии нет. Подвижные строки части (`ParticleDynamics::Particles`)
считаются, неподвижные переписываются в новую версию как есть. Шаг совпадает с `Verlet` и `KDK`
над SoA побитово.

Те же половины на GPU — `Integrators::Wgpu::VerletPredict` и другие (цель `Integrators.wgpu`,
шейдеры в `shaders/`): часть — один запуск; совпадают с CPU с точностью округления.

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
