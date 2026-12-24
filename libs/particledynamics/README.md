# ParticleDynamics: контракты и поля частиц

Header-only библиотека (`libs/`, цель `ParticleDynamics`): обычные контракты и данные без runtime.
Подключение: `#include <particledynamics/Fields.hpp>`, в xmake — `add_deps("ParticleDynamics")`.

| Файл | Содержимое |
|---|---|
| `Fields.hpp` | теги полей `Pos`, `Vel`, `Force` (колонки x, y, z), `InvMass`, `DataId`, `ElementMass`, `ElementLj` |
| `Particles.hpp` | `Particles` — части с полями (`Data::Table`) |
| `IntegratorAPI.hpp` | схема шага (`Compute::Function buildStep(const Compute::Function& interactions)`) |
| `ParticleSink.hpp` | контракт приёмника частиц `ParticleSinkAPI` и пакет `ParticleBatch` для внешних генераторов сцен |

Сетка соседей вернётся вместе с `Space` ([границы](../../docs/ru/plans/Simulation.md#границы-симуляции)).
