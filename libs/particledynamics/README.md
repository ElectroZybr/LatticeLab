# ParticleDynamics: контракты и поля частиц

Header-only библиотека (`libs/`, цель `ParticleDynamics`): обычные контракты и данные без runtime.
Подключение: `#include <particledynamics/Fields.hpp>`, в xmake — `add_deps("ParticleDynamics")`.

| Файл | Содержимое |
|---|---|
| `Fields.hpp` | теги полей `Pos`, `Vel`, `Force` (колонки x, y, z) и `InvMass` |
| `Particles.hpp` | `Particles` — части с полями (`Data::Table`) и подвижными строками каждой части: подвижные первыми |
| `IntegratorAPI.hpp` | схема шага: её половины — стадии-дети её узла; первые `before()` идут до остальных стадий шага, прочие — после |
| `ParticleSource.hpp` | `ParticleSourceAPI` — частицы для читателей: поля частей, опубликованные в конце шага (`Data::Publication`), и таблица видов; `ParticleSource<Kind>` — стадия этой точки: последние версии `Pos` и `Kind` всех частей уходят читателям без копии |

Сетка соседей вернётся вместе с `Space` ([границы](../../docs/ru/plans/Simulation.md#границы-симуляции)).
