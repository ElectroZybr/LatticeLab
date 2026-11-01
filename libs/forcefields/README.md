# ForceFields

Силы между частицами: модель и исполнители рядом, как в `boundaries`. Обычный C++, без runtime.

| Цель | Содержимое |
|---|---|
| `ForceFields` | модель, header-only: `LennardJones` — ε, σ, радиус обрезки; сила и энергия пары, энергия сдвинута к нулю на обрезке |
| `ForceFields.cpu` | `addPairForces` — каждая пара полным перебором; строки `[begin, end)` суммируют свою силу и могут идти на разных потоках; периодические оси `Boundaries::Space` — минимальным образом. `PairForces` — стадия шага (`ParticleDynamics::ForceField`): читает позиции, пишет силы подвижных частиц |

Над полями частей — модель `ForceFields::Pairs` (Pos, Force → Force, видит все части) и ядро
`ForceFields::Cpu::Pairs` (`forcefieldscpu/Stages.hpp`): строка части чувствует все строки всех
частей одной суммой в порядке частей, поэтому силы побитово равны перебору по одной таблице.
На GPU — `ForceFields::Wgpu::Pairs` (цель `ForceFields.wgpu`, `shaders/Pairs.wgsl`): запуск на
каждую часть-источник позиций, первый начинает с прежних сил, следующие прибавляют.

Сетка соседей по `Space` придёт другой реализацией той же работы
([план](../../docs/ru/plans/Simulation.md#границы-симуляции)). В ClassicMD стадия
`PairForces` — узел `interactions/forces/lj`.

```sh
xmake build ForceFields.tests && xmake run ForceFields.tests
xmake run ForceFields.bench
```
