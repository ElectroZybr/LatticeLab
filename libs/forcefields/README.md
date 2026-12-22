# ForceFields

Силы между частицами поверх `Compute`: чистая модель и зеркальные бэкенды `cpu`/`wgpu`. Обычный
C++, без runtime `Lattice` и зависимости от `Parallel`.

## Граница

- **Слой:** библиотеки симуляции (`libs/`).
- **Зависит от:**
  - `ForceFields` (header-only): `Boundaries`, `Compute`.
  - `ForceFields.cpu` (static): `ForceFields`, `Compute.cpu`.
  - `ForceFields.wgpu` (header-only): `ForceFields`, `Compute.wgpu`.
- **Чего не делает:** не зависит от runtime `Lattice`, не владеет буферами частиц и не знает
  предметных сущностей (`Atoms`, `ClassicMD`).

## Цели и API

| Цель | Содержимое |
| --- | --- |
| `ForceFields` (`forcefields/`) | `LennardJones.hpp` (16-байтная WGSL-совместимая структура: ε, σ, радиус обрезки; сила и энергия пары, энергия сдвинута к нулю на обрезке), `Signature.hpp` (`Pairs`: `const Compute::All<Pos>&`, `Compute::Sum<Force>`, `const Boundaries::SpaceBox&`, `const LennardJones&`) |
| `ForceFields.cpu` (`forcefields-cpu/`) | `Pairs.{hpp,cpp}`: `addPairForces` (полный перебор для тестов/бенчей, периодические оси `Geometry::Space` минимальным образом), `pairsScalar` (накопление в `Sum<Force>` по всем частям `All<Pos>`), `registerPairs(Compute::Runtime&)` |
| `ForceFields.wgpu` (`forcefields-wgpu/`) | `Pairs.hpp` (header-only): `kPairsShader` (`shaders/Pairs.wgsl`), `pairs` (отдельный `dispatch` на каждую непустую часть `All<Pos>`, накопление в `Sum<Force>`), `registerPairs(Compute::Runtime&)` |

Сетка соседей по `Space` придёт другой реализацией той же работы
([план](../../docs/ru/plans/Simulation.md#границы-симуляции)). В `ClassicMD` операция `Pairs` —
стадия `interactions/forces/lj`.

```sh
xmake build -y ForceFields.tests ForceFields.bench && xmake run ForceFields.tests
xmake run ForceFields.bench
```
