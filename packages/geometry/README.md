# Geometry (пакет)

Инфраструктурный пакет Lattice без корневой ветки (`autoStart = false`): регистрирует параметризуемые
узлы CSG/SDF-дерева поверх `Geometry::ShapeNodeAPI` для сосудов (`ClassicMD/space`), областей спавна
(`Generators`) и будущих зон/датчиков.

## Граница

- **Слой:** инфраструктурные пакеты.
- **Зависит от:** `Geometry` (`libs/geometry`), `Lattice`.
- **Отдаёт:** реализации `Geometry::ShapeNodeAPI` через `provide`:
  `Geometry::Box`, `Geometry::Sphere`, `Geometry::Cylinder`, `Geometry::Capsule`,
  `Geometry::Plane`, `Geometry::Tube`, `Geometry::Formula`, `Geometry::Group`.
  Общие параметры каждого узла: `position`, `rotation` (градусы XYZ), `scale`, `round`, `shell`,
  `op` (`add` / `subtract` / `intersect` / `smooth_add`), `smooth`, `material`. У `Group` дополнительно
  `periodic` и свёртка дочерних `ShapeNodeAPI`.
- **Не делает:** не знает о симуляции, `Boundaries`, `Compute` и рендере; не создаёт собственных
  корневых веток.
