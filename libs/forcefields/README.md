# ForceFields

Силы между частицами: модель и исполнители рядом, как в `boundaries`. Обычный C++, без runtime.

| Цель | Содержимое |
|---|---|
| `ForceFields` | модель, header-only: `LennardJones` — ε, σ, радиус обрезки; сила и энергия пары, энергия сдвинута к нулю на обрезке |
| `ForceFields.cpu` | `addPairForces` — каждая пара полным перебором; строки `[begin, end)` суммируют свою силу и могут идти на разных потоках; периодические оси `Boundaries::Space` — минимальным образом |

Сетка соседей по `Space` придёт другой реализацией той же работы
([план](../../docs/ru/plans/Simulation.md#границы-симуляции)). Стадия шага ClassicMD —
`PairForces` (`step/forces/lj`).

```sh
xmake build ForceFields.tests && xmake run ForceFields.tests
xmake run ForceFields.bench
```
