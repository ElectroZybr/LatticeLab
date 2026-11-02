# Integrators

Статическая библиотека (`libs/`, цель `Integrators`): схемы шага. `Scheme` — реализация
`ParticleDynamics::IntegratorAPI`: шаг по времени и половины-стадии вокруг остальных стадий
шага. Подключение: `#include <integrators/Stages.hpp>`, в xmake — `add_deps("Integrators")`.

Половины схем над полями частей (`<integrators/Stages.hpp>`) — модели стадий и ядра CPU для
исполнителя шага ([проект](../../docs/ru/articles/StepRuntime.md#стадии-и-ядра)):

| Модель | Читает → пишет | Ядро |
|---|---|---|
| `VerletPredict` | Pos, Vel, Force, InvMass → Pos, Force (с нуля) | `Cpu::VerletPredict` |
| `VerletCorrect` | Vel, Force, `PrevForce`, InvMass → Vel | `Cpu::VerletCorrect` |
| `KdkKickDrift` | Pos, Vel, Force, InvMass → Pos, Vel, Force (с нуля) | `Cpu::KdkKickDrift` |
| `KdkKick` | Vel, Force, InvMass → Vel | `Cpu::KdkKick` |

`PrevForce` — `Parallel::StepStart<Force>`: не хранилище, а версия поля Force, с которой
начался шаг; исполнитель держит её до конца шага. Версии неизменяемы, обмена колонок и копии нет. Подвижные строки части (`ParticleDynamics::Particles`)
считаются, неподвижные переписываются в новую версию как есть. Прежние `Verlet` и `KDK` над
одной таблицей удалены; их замеры — прогон `r0020` в `lbm`.

Те же половины на GPU — `Integrators::Wgpu::VerletPredict` и другие (цель `Integrators.wgpu`,
шейдеры в `shaders/`): часть — один запуск; совпадают с CPU с точностью округления.

Пакет ставит схему реализацией слота, половины — её дети с ядром `cpu`, например ClassicMD:

```cpp
constinit const Lattice::Implementation implementations[] = {
    Lattice::implementation<ParticleDynamics::IntegratorAPI,
                            composeIntegrator<Integrators::VerletPredict, Integrators::VerletCorrect>>("Verlet"),
    Lattice::implementation<ParticleDynamics::IntegratorAPI,
                            composeIntegrator<Integrators::KdkKickDrift, Integrators::KdkKick>>("KDK"),
};
```

```sh
xmake build Integrators.tests && xmake run Integrators.tests
```
