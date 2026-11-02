# ParticleDynamics: контракты и поля частиц

Header-only библиотека (`libs/`, цель `ParticleDynamics`): обычные контракты и данные без runtime.
Подключение: `#include <particledynamics/Fields.hpp>`, в xmake — `add_deps("ParticleDynamics")`.

| Файл | Содержимое |
|---|---|
| `Fields.hpp` | теги полей `Pos`, `Vel`, `Force` (колонки x, y, z) и `InvMass` |
| `Particles.hpp` | `Particles` — части с полями (`Data::Parts`) и подвижными строками каждой части: подвижные первыми |
| `IntegratorAPI.hpp` | схема шага: её половины — стадии-дети её узла; первые `before()` идут до остальных стадий шага, прочие — после |
| `ParticleSource.hpp` | `ParticleSourceAPI` — позиции и виды частиц как Dataset для читателей; `publish` — блок колонок одной версией |
| `ParticlePublisher.hpp` | `ParticlePublisher<Kind>` — стадия публикации: последние версии `Pos` и поля вида `Kind` всех частей (`Particles`) подряд новой версией таблицы, таблица видов — при её изменении; отдаёт `ParticleSourceAPI` |

Сетка соседей вернётся вместе с `Space` ([границы](../../docs/ru/plans/Simulation.md#границы-симуляции)).
