# Graphics: ветка рендера окна

Пакет. `compose.cpp` собирает минимальную ветку рендера одного окна: кадр и пустой вьюпорт.
Что показывает сцена — сферы, стенки, свет — это дети из каталога пакета, их ставит
конфигурация (`config/Scene.toml`). Ветку вкладывает Shell: `root.compose("Graphics", "render")`.
Окно и устройства ввода принадлежат Shell, ветка берёт окно из окружения
(`require<WindowAPI>`). Устройство и домены памяти — из ветки [Nodes](../nodes/README.md).
Общая картина — [целевая композиция](../../docs/ru/articles/Pipelines.md).

```text
Graphics:render                         объект Render: FrameAPI; surface, depth, RenderLayout внутри; param cursor
├── Slot<LightingModel>:lighting        модель освещения окна: BlinnPhong
└── main                                вьюпорт — сцена: объект Viewport на узле ветки
    ├── Camera:camera                   param position
    ├── Slot<TransformController>:controller   choice TrackballCamera, …
    ├── Spheres:atoms                   из конфигурации: частицы, которые публикует дерево
    │   ├── Input:positions, particleKinds   Transfer::Input в памяти GPU ← ParticleSourceAPI
    │   ├── SphereKinds:kinds           таблица видов: цвет, непрозрачность, specular, shininess, радиус
    │   ├── Input:table                 таблица видов на GPU (SphereKind)
    │   └── Slot<SphereRenderer>:renderer   Impostor; программа — при первом draw
    ├── Walls:vessel                    из конфигурации: стенки опубликованных границ
    │   ├── Input:boundaries            Transfer::Input в host-памяти ← BoundarySourceAPI
    │   ├── SdfMesh:mesh                сетка по SDF на GPU; param resolution
    │   └── Slot<MeshRenderer>:renderer     Shaded
    └── Light:sun, Light:fill           из конфигурации
```

* **Минимальная ветка.** `compose` создаёт только `Render`, вьюпорт `main`, камеру и слот
  контроллера. Всё, что рисуется, — реализации каталога (`Spheres`, `Walls`, `Light`),
  собранные конфигурацией той же функцией, что из кода.
* **Graphics не знает о симуляции.** Данные приходят через контракты библиотек
  (`ParticleDynamics::ParticleSourceAPI`, `Boundaries::BoundarySourceAPI`), найденные через
  Context, и `Transfer::Input` в нужном домене. Без источника объект не собирается:
  конфигурация предупреждает, окно работает пустым.
* **Ленивые программы.** Слот реализации отрисовки (`renderer`) — у объекта, которому она
  нужна. Реализация дешёвая: шейдер и pipeline создаются при первом draw. Объект получает
  реализацию в `configure` (`setRenderer`), поэтому её замена не пересобирает ни объект, ни его
  входы.
* **Материал и освещение.** `Material` — общая запись всех реализаций отрисовки (цвет и
  непрозрачность, свечение, параметры модели). Модель освещения — слот `lighting` у
  `Render`; её WGSL (`Material`, свет сцены, `shade`) реализации ставят перед своим
  шейдером. Новая модель пересобирает только программы; без модели освещённое не рисуется.
* **Внутреннее — не узлы.** `Surface`, depth и `RenderLayout` — члены `Render`; программы —
  члены реализаций.
* **`configure`** назначает вьюпорты `Render`, объекты, свет и контроллер каждого вьюпорта и
  реализацию отрисовки каждого объекта.
* **Цель ввода** — `Focus<InputTargetAPI>` ветки: `Render` сообщает о вьюпорте под курсором
  (`onHover`), композиция выбирает его контроллер; роутеру цель назначает Shell.

Код модуля `graphics/` разложен по уровням:

| Где | Что внутри |
|---|---|
| корень `graphics/` | Базовые инструменты: обёртки над wgpu (`RenderPipeline`, `RenderPass`, `RenderLayout`, `Surface`), кадр и сцена (`Render`, `Viewport`, `SceneObject`), материал и освещение (`Material`, `LightingModel`), данные отображения (`GpuMesh`, `SdfMesh`, `SurfaceNets`, `SphereKinds`), контроллеры |
| `renderers/` | Операции отрисовки (`SphereRenderer`, `MeshRenderer`) и их реализации (`ImpostorSpheres`, `ShadedMesh`): шейдер, layout, bindings, draw |
| `objects/` | Объекты сцены: `Camera`, `Light`, `Spheres`, `MeshObject`; данные — от владельца выше, реализация отрисовки — назначенная |
| `shaders/` (корень пакета) | WGSL реализаций и `SdfMesh`; `lighting/` — модели освещения |

Включения: `<graphics/objects/Spheres.hpp>`, внутри папки — `"Spheres.hpp"`.

| Класс | Назначение |
|---|---|
| `Render` | Кадр окна: `update()` контроллеров, `render()` вьюпортов по слоям, present; surface, depth, `RenderLayout`, курсор |
| `Viewport` | Сцена: область (`ViewportArea`), камера, объекты; uniform камеры — bind group 0 всех программ объектов |
| `SceneObject` | Всё, что рисуется: transform и `render(pass, ViewState)` |
| `Spheres` | Сферы опубликованных частиц: центры (колонки x, y, z), виды частиц и таблица видов — три `Transfer::Input` |
| `MeshObject` | Сетка (`GpuMesh`) со стилем `MeshStyle`: материал и режим отображения (CAD) |
| `SdfMesh` | Поверхность программы формы — surface nets на GPU; границы — `set()` или вход опубликованных блоков (`Boundaries::Published`) |
| `SphereKinds` | Таблица видов сфер (`Lattice::Table`): строка на вид — материал и радиус; публикуется записями `SphereKind` при изменении |
| `Material`, `LightingModel`, `BlinnPhong` | Запись материала; модель освещения — WGSL с `shade`; Ламберт и блик Блинна–Фонга (`params`: specular, shininess) |
| `ImpostorSpheres`, `ShadedMesh` | Реализации отрисовки: импосторы с `frag_depth`; освещённые треугольники и линии кромок |
| `RenderLayout` | Общее для программ окна: форматы цвета и глубины, layout группы камеры |
| `Camera`, `Ray`, `FreeCameraController`, … | Камера, лучи, контроллеры (`TransformController`, цель ввода `InputTargetAPI`) |

```wgsl
struct Camera { viewProjection: mat4x4<f32>, view: mat4x4<f32>, projection: mat4x4<f32>, position: vec4<f32> };
@group(0) @binding(0) var<uniform> camera: Camera;
```

```sh
xmake build -y Graphics.tests && xmake run Graphics.tests
```

## Сферы из опубликованных данных

```cpp
BlinnPhong lighting;
layout.setLighting(&lighting);                                 // в ветке — слот lighting
Transfer::Input positions{particles.positions(), gpu.memory()}; // колонки x, y, z f32
Transfer::Input kinds{*particles.kinds(), gpu.memory()};        // u32
SphereKinds table{cpu.memory().provider()};                     // строка на вид
Transfer::Input kindsOnGpu{table.source(), gpu.memory()};       // SphereKind: материал, радиус
Spheres spheres{positions, &kinds, kindsOnGpu};
ImpostorSpheres impostors{layout};
spheres.setRenderer(&impostors);                                // программа — при первом draw
```

Таблица видов задаётся в конфигурации:

```toml
[Shell.render.main.Spheres.atoms]
kinds = { columns = ["r", "g", "b", "opacity", "specular", "shininess", "radius"], rows = [
    [0.85, 0.85, 0.9, 1.0, 0.3, 32.0, 0.5],
] }
```

* Вид частицы — номер строки таблицы (по модулю числа строк). Изменённая таблица (из CLI,
  конфигурации) публикуется в `maintain`.
* Входы следуют за последней версией Source и сами переходят на новую раскладку (другое число
  частиц). Виды, число строк которых не совпадает с центрами (они пришли с другого шага),
  не используются до совпадения: сферы рисуются видом 0.
* Draw удерживает использованные версии (`RenderPass::keepAlive`) до физического завершения
  кадра; закрытый вход становится `idle()`, когда Link опустошён и кадры их отпустили.
* Совместимый Source на том же GPU читается на месте (alias), без копии.
