# Boundaries

Границы симуляции: пространство (коробка и периодические оси), SDF-форма сосуда как программа,
материалы поверхностей и законы стенок. Модель и исполнители лежат рядом, но в разных целях.
Обычный C++, без runtime.

## Граница

- **Слой:** библиотеки симуляции.
- **Зависит от:** Transfer (`Published` как данные для читателей); `.cpu` — Data,
  ParticleDynamics и Parallel (стадии над полями частиц), Tasks; `.wgpu` — Wgpu.
- **Подключение:** `add_deps("Boundaries")` / `"Boundaries.cpu"` / `"Boundaries.wgpu"`,
  `#include <boundaries/Shape.hpp>`, `<boundariescpu/Walls.hpp>`, `<boundarieswgpu/Stages.hpp>`.
- **Не делает:** не знает атомов и MD. `Walls` и `wrapPositions` работают над колонками строк,
  откуда бы они ни пришли; от частиц зависят только стадии (`Wrap`, `WallConstraint`,
  `WallForce`). Ничего не рисует.

```cpp
namespace Boundaries {
// Модель — Boundaries.
class Space;                    // коробка: origin, size, периодические оси; minimumImage, wrap, contains
class Shape;                    // SDF-форма: примитивы и операции; compile() → Program; bounds() → Bounds
struct Bounds;                  // коробка формы: min, max; неограниченная сторона — ±inf; empty(), bounded()
struct Program;                 // постфиксные инструкции — один буфер для CPU и GPU
uint32_t faceOf(uint32_t instruction, uint32_t part); // грань поверхности: инструкция и часть (грань, полоса, угол…)
std::expected<Shape, ShapeError> parseShape(std::string_view text); // "cube(10)", "periodic(tube(5), 0, 10, 0)"…
struct Material;                // закон поверхности и его параметры: Laws::Open, Hard, Soft
struct Published;               // блок для читателей: коробка и программа; encode / decode
struct BoundarySourceAPI {      // границы симуляции как данные: новая версия при смене коробки или формы
    virtual Transfer::Source& boundaries() = 0;
};

namespace Cpu {                 // Boundaries.cpu
class Geometry;                 // вычисление программы: distance, sample, normals, face
class Walls;                    // стенки по материалам: addForces (Soft), constrain (Hard) над колонками строк
void wrapPositions(const Space&, std::span<float> x, std::span<float> y, std::span<float> z);
class Domain;                   // форма с текстом и версией, коробка из неё (spaceOf); setShapeText отказывает через std::expected
class WallLaws;                 // закон стенок: setLaw, setRestitution, setStiffness, setRange, setExponent; walls() следует версии домена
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
std::string generateDistance(const Program&, std::string_view name); // WGSL расстояния без интерпретатора
std::string generateFace(const Program&, std::string_view name);     // WGSL грани ближайшей поверхности
}
}
```

Шейдеры — в `shaders/` и читаются при создании объекта.

```sh
xmake build Boundaries.tests && xmake run Boundaries.tests
xmake run Boundaries.bench
```
