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
| `ForceFields` (`forcefields/`) | `LennardJones.hpp` (`LjParams`, `LjConfig`, `LjPair` по правилу Лоренца — Бертло, `LjMixTable = Data::Tensor<LjPair, 2>` на `kMaxLjSpecies = 128`), `Signature.hpp` (`MixLj`, `LennardJones`: `All<Pos>`, `All<DataId>`, `Sum<Force>`, `SpaceBox`, `LjMixTable`), `Pairs.hpp` (`LennardJonesForce : Compute::FunctionSourceAPI` с `whenChanged(MixLj)` и одноэкземплярной `LjMixTable`) |
| `ForceFields.cpu` (`forcefields-cpu/`) | `Pairs.{hpp,cpp}` (`addPairForces`, `mixLjScalar`, `pairsScalar`), `Register.hpp` (`ForceFields::Cpu::registerKernels`, без зависимости от WGPU) |
| `ForceFields.wgpu` (`forcefields-wgpu/`) | `Pairs.hpp` (`kMixLjShader`, `kPairsShader`, `mixLj`, `pairs`), `Register.hpp` (`ForceFields::Wgpu::registerKernels`) |

Сетка соседей по `Space` придёт другой реализацией той же работы
([план](../../docs/ru/plans/Simulation.md#границы-симуляции)). В `ClassicMD` операция `LennardJones` —
стадия `lj`.

```sh
xmake build -y ForceFields.tests ForceFields.bench && xmake run ForceFields.tests
xmake run ForceFields.bench
```
