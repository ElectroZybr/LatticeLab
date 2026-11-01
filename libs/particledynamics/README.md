# ParticleDynamics: контракты и хранилище частиц

Header-only библиотека (`libs/`, цель `ParticleDynamics`): обычные контракты и данные без runtime.
Подключение: `#include <particledynamics/ParticleStorage.hpp>`, в xmake — `add_deps("ParticleDynamics")`.

| Файл | Содержимое |
|---|---|
| `ParticleStorage.hpp` | `ParticleStorage : Data::SoA` — позиции, скорости, силы; подвижные частицы первыми |
| `IntegratorAPI.hpp` | схема шага: когда двигать частицы, запускать остальной шаг и обновлять скорости |
| `ForceField.hpp`, `BoundaryCondition.hpp` | контракты стадий шага — `Parallel::StageAPI`: стадия объявляет колонки, которые читает и пишет |
| `ParticleSource.hpp` | `ParticleSourceAPI` — позиции и виды частиц как Dataset для читателей; `publishColumns<Tags...>` — публикация колонок `SoA` одним блоком |

Сетка соседей вернётся вместе с `Space` ([границы](../../docs/ru/plans/Simulation.md#границы-симуляции)).

```sh
xmake build ParticleDynamics.tests && xmake run ParticleDynamics.tests
```
