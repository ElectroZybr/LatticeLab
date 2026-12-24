# Boundaries

Границы симуляции: пространство (`SpaceBox`), SDF-форма сосуда (`Domain`), материалы и законы стенок (`WallLaws`) и стадии поверх автономного движка `Compute` (`Wrap`, `WallConstraint`, `WallForce`) над стандартными `Data::Array<Geometry::Instruction>` и `Data::Array<Material>`.

## Граница

- **Слой:** библиотеки симуляции (`libs/`), без runtime Lattice и без `Parallel`.
- **Зависит от:** `Boundaries` → `Geometry`, `ParticleDynamics`, `Compute`; `Boundaries.cpu` → `Boundaries`, `Compute.cpu`; `Boundaries.wgpu` → `Boundaries`, `Compute.wgpu`, `Geometry.wgpu` (без зависимости от `Boundaries.cpu`).
- **Подключение:** `<boundaries/{Laws,Materials,Checks,Domain,SpaceBox,WallLaws,Signature}.hpp>`, `<boundaries-cpu/{Wrap,Walls,Register}.hpp>`, `<boundaries-wgpu/{Wrap,Walls,Register}.hpp>`.
- **Не делает:** не знает о `particles_.mobile`, не владеет `Wgpu::Device&`, не объявляет пользовательских `ViewTraits`/`Surfaces`-обёрток, не смешивает CPU и WGPU-заголовки (`boundaries-cpu/` не зависит от `boundaries-wgpu/`), не зависит от `Lattice::PipelineAPI`, ничего не рисует.

```cpp
// Модель (boundaries/)
struct SpaceBox;   // 64B WgslUniformCompatible: origin, size, inverse, periodic; from(), wrapDelta()
class Domain;      // Geometry::ShapeSourceAPI: SDF-форма + lock-free ShapeSnapshot, владеет spaceBox() и code()
class WallLaws;    // Compute::FunctionSourceAPI: hard / soft / open, владеет materials(), отдаёт function()

struct Wrap           { using Signature = void(Pos&, const SpaceBox&); };
struct WallConstraint { using Signature = void(Pos&, Vel&, const Data::Array<Geometry::Instruction>&,
                                               const Data::Array<Material>&); };
struct WallForce      { using Signature = void(const Pos&, Compute::Sum<Force>,
                                               const Data::Array<Geometry::Instruction>&,
                                               const Data::Array<Material>&); };

// Регистрация реализаций в Compute::KernelRegistry (Runtime / ComputeAPI)
Boundaries::Cpu::registerKernels(registry);
Boundaries::Wgpu::registerKernels(registry);
```

## Устройство

| Цель | Каталог | Содержимое |
| --- | --- | --- |
| `Boundaries` | `boundaries/` | `Laws.hpp`, `Materials.hpp`, `Checks.hpp`, `Domain.hpp`, `SpaceBox.hpp`, `WallLaws.hpp`, `Signature.hpp` |
| `Boundaries.cpu` | `boundaries-cpu/` | `Wrap.hpp`, `Walls.{hpp,cpp}`, `Register.hpp` (`Boundaries::Cpu::registerKernels`) |
| `Boundaries.wgpu` | `boundaries-wgpu/` | header-only: `Wrap.hpp`, `Walls.hpp`, `Register.hpp` (`Boundaries::Wgpu::registerKernels`) |

Шейдеры `shaders/Field{Wrap,Constrain,Forces}.wgsl` читаются при компиляции программы (`sourceGenerator` для стенок с `Geometry.wgsl`, проверки `WORKGROUP = 64`, `LAW_HARD = 1`, `LAW_SOFT = 2`) и раскладываются рядом с артефактами через `lab.layout`.

## Проверка

```sh
xmake build -y Boundaries.tests Boundaries.bench
./build/tests/Boundaries.tests
./build/bench/Boundaries.bench Walls -v
```
