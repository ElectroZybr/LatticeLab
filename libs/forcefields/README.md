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
| `ForceFields` (`forcefields/`) | `LennardJones.hpp` (16-байтная WGSL-совместимая структура: ε, σ, радиус обрезки; сила и энергия пары, энергия сдвинута к нулю на обрезке), `Signature.hpp` (`Pairs`: `const Compute::All<Pos>&`, `Compute::Sum<Force>`, `const Boundaries::SpaceBox&`, `const LennardJones&`), `Pairs.hpp` (`LennardJonesForce : Compute::FlowSourceAPI` без бэкендов) |
| `ForceFields.cpu` (`forcefields-cpu/`) | `Pairs.{hpp,cpp}` (`addPairForces`, `pairsScalar`), `Register.hpp` (`ForceFields::Cpu::registerKernels`, без зависимости от WGPU) |
| `ForceFields.wgpu` (`forcefields-wgpu/`) | `Pairs.hpp` (`kPairsShader`, `pairs`), `Register.hpp` (`ForceFields::Wgpu::registerKernels`) |

Сетка соседей по `Space` придёт другой реализацией той же работы
([план](../../docs/ru/plans/Simulation.md#границы-симуляции)). В `ClassicMD` операция `Pairs` —
стадия `interactions/lj`.

```sh
xmake build -y ForceFields.tests ForceFields.bench && xmake run ForceFields.tests
xmake run ForceFields.bench
```
