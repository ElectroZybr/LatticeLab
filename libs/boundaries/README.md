# Boundaries

Границы симуляции: пространство (`SpaceBox`), SDF-форма сосуда (`Domain`), материалы и законы стенок (`WallLaws`) и стадии поверх автономного движка `Compute` (`Wrap`, `WallConstraint`, `WallForce`) над стандартными `Data::Array<Geometry::Instruction>` и `Data::Array<Material>`.

## Граница

- **Слой:** библиотеки симуляции (`libs/`), без runtime Lattice и без `Parallel`.
- **Зависит от:** `Boundaries` → `Geometry`, `ParticleDynamics`, `Compute`; `Boundaries.cpu` → `Boundaries`, `Compute.cpu`; `Boundaries.wgpu` → `Boundaries`, `Compute.wgpu`, `Geometry.wgpu` (без зависимости от `Boundaries.cpu`).
- **Подключение:** `<boundaries/{Laws,Materials,Checks,Domain,SpaceBox,WallLaws,Signature}.hpp>`, `<boundaries-cpu/{Wrap,Walls}.hpp>`, `<boundaries-wgpu/{Wrap,Walls}.hpp>`.
- **Не делает:** не знает о `particles_.mobile`, не владеет `Wgpu::Device&`, не объявляет пользовательских `ViewTraits`/`Surfaces`-обёрток, не зависит от `Lattice::PipelineAPI`, ничего не рисует.

```cpp
// Модель (boundaries/)
struct SpaceBox;   // 64B WgslUniformCompatible: origin, size, inverse, periodic; from(), wrapDelta()
class Domain;      // SDF-форма с текстом и версией, spaceOf(), checkPeriodicSeams()
class WallLaws;    // hard / soft / open; sync(Data::Array<Instruction>&, Data::Array<Material>&, rt)

struct Wrap           { using Signature = void(Pos&, const SpaceBox&); };
struct WallConstraint { using Signature = void(Pos&, Vel&, const Data::Array<Geometry::Instruction>&,
                                               const Data::Array<Material>&); };
struct WallForce      { using Signature = void(const Pos&, Compute::Sum<Force>,
                                               const Data::Array<Geometry::Instruction>&,
                                               const Data::Array<Material>&); };

// Привязка реализаций напрямую к Compute::fn<Desc>()
auto wrap = Compute::fn<Boundaries::Wrap>("wrap");
wrap.impl("scalar", Boundaries::Cpu::wrapScalar);
wrap.impl("wgpu",   Boundaries::Wgpu::wrap, &Boundaries::Wgpu::kWrapShader);

auto walls = Compute::fn<Boundaries::WallConstraint>("walls");
walls.impl("scalar", Boundaries::Cpu::wallConstraintScalar);
walls.impl("wgpu",   Boundaries::Wgpu::wallConstraint, &Boundaries::Wgpu::kWallConstraintShader);
```

## Устройство

| Цель | Каталог | Содержимое |
| --- | --- | --- |
| `Boundaries` | `boundaries/` | `Laws.hpp`, `Materials.hpp`, `Checks.hpp`, `Domain.hpp`, `SpaceBox.hpp`, `WallLaws.hpp`, `Signature.hpp` |
| `Boundaries.cpu` | `boundaries-cpu/` | `Wrap.hpp` (header-only), `Walls.{hpp,cpp}` (`Cpu::Walls` + `Compute`-ядра) |
| `Boundaries.wgpu` | `boundaries-wgpu/` | header-only: `Wrap.hpp`, `Walls.hpp` (`Wgpu::ShaderSpec`, in-place `Field*.wgsl`) |

Шейдеры `shaders/Field{Wrap,Constrain,Forces}.wgsl` читаются при компиляции программы (`sourceGenerator` для стенок с `Geometry.wgsl`, проверки `WORKGROUP = 64`, `LAW_HARD = 1`, `LAW_SOFT = 2`) и раскладываются рядом с артефактами через `lab.layout`.

## Проверка

```sh
xmake build -y Boundaries.tests Boundaries.bench
./build/tests/Boundaries.tests
./build/bench/Boundaries.bench Walls -v
```
