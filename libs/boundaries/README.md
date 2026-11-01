# Boundaries

Границы симуляции: пространство (коробка и периодические оси), SDF-форма сосуда как программа,
материалы поверхностей и законы стенок. Модель и исполнители лежат рядом, но в разных целях.
Обычный C++, без runtime.

## Граница

- **Слой:** библиотеки симуляции.
- **Зависит от:** Transfer (`Published` как данные для читателей); `.cpu` — Data,
  ParticleDynamics (стадии над колонками частиц), Tasks; `.wgpu` — Wgpu.
- **Подключение:** `add_deps("Boundaries")` / `"Boundaries.cpu"` / `"Boundaries.wgpu"`,
  `#include <boundaries/Shape.hpp>`, `<boundariescpu/Walls.hpp>`, `<boundarieswgpu/GpuWalls.hpp>`.
- **Не делает:** не знает атомов и MD. Модель и ядра стенок от тела не зависят: колонки им
  задаёт `ParticleLayout`. От частиц зависят только стадии (`PeriodicWrap`, `HardWalls`,
  `SoftWalls`). Ничего не рисует.

```cpp
namespace Boundaries {
// Модель — Boundaries.
class Space;                    // коробка: origin, size, периодические оси; minimumImage, wrap, contains
class Shape;                    // SDF-форма: примитивы и операции; compile() → Program
struct Program;                 // постфиксные инструкции — один буфер для CPU и GPU
std::expected<Shape, ShapeError> parseShape(std::string_view text); // "cube(10)", "cylinder(5, 10)"…
struct Material;                // закон поверхности и его параметры: Laws::Open, Hard, Soft
struct ParticleLayout;          // какие колонки таблицы частиц читают и пишут стенки, по имени
struct Published;               // блок для читателей: коробка и программа; encode / decode
struct BoundarySourceAPI {      // границы симуляции как данные: новая версия при смене коробки или формы
    virtual Transfer::Source& boundaries() = 0;
};

namespace Cpu {                 // Boundaries.cpu
class Geometry;                 // вычисление программы: distance, sample, normals
class Walls;                    // стенки по материалам: addForces (Soft), constrain (Hard) над строками [begin, end)
void wrapPositions(const Space&, Data::SoA&, const ParticleLayout&, size_t begin, size_t end);
class Domain;                   // коробка и форма с текстом и версией; setOrigin; setSize и setShapeText отказывают через std::expected
class WallLaws;                 // закон стенок: setLaw, setRestitution, setStiffness, setRange, setExponent; walls() следует версии домена
// Стадии шага (Parallel::StageAPI) над ParticleStorage:
class PeriodicWrap;             // BoundaryCondition: заворот по периодическим осям
class HardWalls;                // BoundaryCondition: выталкивание и отражение
class SoftWalls;                // ForceField: мягкий слой у стенок
class BoundaryPublisher;        // стадия публикации (BoundarySourceAPI): Published при смене версии домена
}

// Стадии над полями частей (boundariescpu/Stages.hpp): модель и ядро CPU рядом.
struct Wrap;                    // Pos → Pos: заворот по периодическим осям
struct WallConstraint;          // Pos, Vel → Pos, Vel: жёсткие стенки; prepare() — стенки до ядер
struct WallForce;               // Pos, Force → Force: мягкий слой
namespace Cpu { class Wrap; class WallConstraint; class WallForce; } // ядра; Walls::constrain(Columns), addForces(spans)
namespace Wgpu { class Wrap; class WallConstraint; class WallForce; } // те же на GPU (boundarieswgpu/Stages.hpp, шейдеры Field*.wgsl);
                                                                      // Surfaces — геометрия и материал на устройстве, следуют домену

namespace Wgpu {                // Boundaries.wgpu
class GpuGeometry;              // программа на устройстве
class GpuWalls;                 // те же стенки на GPU над GpuSoA
std::string generateDistance(const Program&, std::string_view name); // WGSL расстояния без интерпретатора
}
}
```

Шейдеры — в `shaders/` и читаются при создании объекта.

```sh
xmake build Boundaries.tests && xmake run Boundaries.tests
xmake run Boundaries.bench
```
