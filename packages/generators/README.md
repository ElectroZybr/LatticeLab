# Generators

Пакет Lattice слоя симуляции (`autoStart = false`): декларативные генераторы начальных сцен частиц
поверх `ParticleDynamics::ParticleSinkAPI`, `Geometry::ShapeSourceAPI` и `Geometry::ShapeNodeAPI`.
Не зависит от `ClassicMD`, `Compute`, `Boundaries` и `Graphics`.

## Граница

- **Слой:** симуляция.
- **Зависит от:** `ParticleDynamics`, `Geometry`, `Lattice`.
- **По договорённости в runtime:** монтирует `ParticleDynamics::ParticleSinkAPI` и (опционально)
  `Geometry::ShapeSourceAPI` из Context; при наличии дочерних узлов `Geometry::ShapeNodeAPI` у
  генератора заполняет их область с опциональной обрезкой по сосуду (`clip_to_vessel`).
- **Отдаёт:** корневую ветку `Generators` (`generate_on_start`, действия `generate` и `clear`)
  и реализации `GeneratorAPI` через `provide`:
  - `Generators::RandomFill` (`count`, `spacing`, `element`, `speed`, `drift`, `margin`, `seed`, `clip_to_vessel`, `enabled`, действия `generate` и `append`) — `O(N)` с 3D пространственной хеш-сеткой;
  - `Generators::LatticeFill` (`lattice ∈ {sc, bcc, fcc}`, `spacing`, `element`, `speed`, `drift`, `margin`, `seed`, `clip_to_vessel`, `enabled`, действия `generate` и `append`) — `O(N)`.
- **Не делает:** не владеет буферами `Data::Table`, не знает про `ClassicMD`/`Compute` и не шагает симуляцию.
