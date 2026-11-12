# Graphics: сцена и кадры

Пакет. `compose.cpp` собирает **сцену** — ветку пакета из `[Startup]` (`Graphics.main = "on"`):
объект `Scene`, слоты модели освещения и контроллера камеры и камеру. Что сцена показывает —
сферы, стенки, свет — это дети из каталога пакета, их ставит конфигурация (`config/Scene.toml`).
Кадры сцены рисует тот, кому они нужны: окно Shell вкладывает реализацию `Graphics::WindowFrame`
(`root.compose("Graphics::WindowFrame", "render")`), и она строит под сценой свой вьюпорт. Нет
потребителей — нет рендера. Окно и устройства ввода принадлежат Shell (`require<WindowAPI>`).
Устройство и домены памяти — из ветки [Nodes](../nodes/README.md).
Общая картина — [целевая композиция](../../docs/ru/articles/Pipelines.md).

```text
Graphics:main                           объект Scene (общий): объекты, свет, буфер света, RenderLayout; params ambient, background
├── Slot<LightingModel>:lighting        модель освещения сцены: BlinnPhong
├── Slot<TransformController>:controller   choice TrackballCamera, …; общий — цель ввода окна
├── Material:plastic, Material:walls    из конфигурации; выбор material — у сцены
├── Camera:front                        param position; ещё камеры — из конфигурации (Graphics::Camera); две и больше — выбор camera у сцены
├── Spheres:atoms                       из конфигурации: частицы, которые публикует дерево
│   ├── Input:positions, particleKinds   Transfer::Input в памяти GPU ← ParticleSourceAPI
│   ├── SphereKinds:kinds, Input:table  таблица видов и она же на GPU (SphereKind)
│   └── Slot<SphereRenderer>:renderer   Impostor; программа — при первом draw
├── Walls:vessel                        из конфигурации: стенки опубликованных границ
│   ├── Input:boundaries                Transfer::Input в host-памяти ← BoundarySourceAPI
│   ├── GpuMesh:mesh                    сетка — только данные
│   ├── SdfMesher:generator             генератор сетки из SDF на GPU; param resolution
│   └── Slot<MeshRenderer>:renderer     Shaded
├── Light:sun, Light:fill               из конфигурации
└── Viewport:window                     строит Graphics::WindowFrame окна; камера — фокус среди камер сцены
Shell
└── Render:render                       Graphics::WindowFrame: Render с SurfaceTarget окна; глобальный param cursor
```

Фон — параметр сцены `background`; `Render` рисует фон сцены нижнего вьюпорта. По умолчанию — ссылка
`&/Theme/palette/bg` из `config/scene.toml` пакета, поэтому палитра меняет и его; без Theme остаётся `#1b1b1f`,
записанный цвет снимает ссылку.

* **Сцена отдельно от кадров.** Сцена не знает, кто её показывает. Вьюпорт — камера сцены и
  область цели; вьюпортов на одну сцену и одну камеру сколько угодно, GPU-данные сцены одни на
  все. `Render` рисует свои вьюпорты в цель (`FrameTarget`): поверхность окна (`SurfaceTarget`)
  или свою текстуру (`TextureTarget`). Кадр — один вызов `Render::frame`; когда рисовать,
  решает вызывающий: Shell — на каждый vsync.
* **Камера — фокус.** Вьюпорт выбирает камеру фокусом `Camera` своей ветки среди камер своей сцены:
  сцена делает кандидатами всех своих детей-камер (`candidates<Camera>()`) — из `compose` и из конфигурации
  (`[Graphics.main.Camera.top]`), камер других сцен вьюпорт не видит. Одна камера выбирается сама; с двумя и
  больше у сцены появляется выбор `camera` — камера её вьюпортов по умолчанию, — а у вьюпорта свой. Пока выбора
  нет, вьюпорт ничего не рисует.
* **Контроллер один на сцену.** Слот `controller` у сцены необязателен: без него камеры двигает
  только код. `Render` отдаёт контроллеру камеру и область вьюпорта под курсором
  (`TransformController::attach`) и делает его целью ввода окна; накопленный ввод
  расходуется в `update`, поэтому повторный вызов в том же кадре камеру не сдвигает. Курсор
  контроллер меряет по настоящему размеру вьюпорта в цели (`ViewportArea::extent`, его ставит
  `Render` каждый кадр). `cursor` окна — глобальный параметр: бинды ищут экспорты от контроллера,
  а окно ему не предок. `rotationSpeed` контроллера — множитель вращения мышью (1,5 по умолчанию).
* **Graphics не знает о симуляции.** Данные приходят через контракты библиотек
  (`ParticleDynamics::ParticleSourceAPI`, `Boundaries::BoundarySourceAPI`), найденные через
  Context, и `Transfer::Input` в нужном домене. Без источника объект не собирается:
  конфигурация предупреждает, сцена работает пустой.
* **Ленивые программы.** Слот реализации отрисовки (`renderer`) — у объекта, которому она
  нужна. Реализация дешёвая: шейдер и pipeline создаются при первом draw. Объект получает
  реализацию в `configure` (`setRenderer`), поэтому её замена не пересобирает ни объект, ни его
  входы.
* **Материал и освещение.** `Material` — общая запись всех реализаций отрисовки (цвет и
  непрозрачность, свечение, параметры модели). Модель освещения — слот `lighting` сцены; её
  WGSL (`Material`, свет сцены, `shade`) реализации ставят перед своим шейдером. Новая модель
  пересобирает только программы; без модели освещённое не рисуется.
* **Один формат цвета.** Программы объектов строятся на `RenderLayout` сцены, поэтому все цели
  сцены — в его формате (BGRA8); `Render::setViewports` отвергает вьюпорт чужого формата.
* **Внутреннее — не узлы.** Цель кадра, depth и `RenderLayout` — члены `Render` и `Scene`;
  программы — члены реализаций.
* **`configure`** сцены назначает ей объекты, свет, модель освещения и контроллер, вьюпортам —
  камеры, объектам — материал и реализацию отрисовки.

Код модуля `graphics/` разложен по уровням:

| Где | Что внутри |
|---|---|
| корень `graphics/` | Базовые инструменты: обёртки над wgpu (`RenderPipeline`, `RenderPass`, `RenderLayout`, `Surface`), сцена и кадр (`Scene`, `Viewport`, `Render`, `FrameTarget`, `SceneObject`), материал и освещение (`Material`, `LightingModel`), данные отображения (`GpuMesh`, `SdfMesh`, `DualContour`, `SphereKinds`), контроллеры |
| `renderers/` | Операции отрисовки (`SphereRenderer`, `MeshRenderer`) и их реализации (`ImpostorSpheres`, `ShadedMesh`): шейдер, layout, bindings, draw |
| `objects/` | Объекты сцены: `Camera`, `Light`, `Spheres`, `MeshObject`; данные — от владельца выше, реализация отрисовки — назначенная |
| `shaders/` (корень пакета) | WGSL реализаций и `SdfMesher`; `lighting/` — модели освещения |

Включения: `<graphics/objects/Spheres.hpp>`, внутри папки — `"Spheres.hpp"`.

| Класс | Назначение |
|---|---|
| `Scene` | Мир: объекты, свет и его буфер, `RenderLayout`, контроллер камеры |
| `Viewport` | Вид сцены: область (`ViewportArea`) и камера; uniform камеры и свет сцены — bind group 0 всех программ объектов |
| `Render` | Кадр цели по вызову: курсор и контроллер, `update()` контроллеров, `render()` вьюпортов по слоям, present; цель и depth |
| `FrameTarget` | Куда рисует `Render`: `SurfaceTarget` — поверхность окна, `TextureTarget` — своя текстура (CopySource, TextureBinding) |
| `SceneObject` | Всё, что рисуется: transform и `render(pass, ViewState)` |
| `Spheres` | Сферы опубликованных частиц: центры (колонки x, y, z), виды частиц и таблица видов — три `Transfer::Input` |
| `MeshObject` | Сетка (`GpuMesh`) со стилем `MeshStyle` — оси отображения как в CAD: поверхность (`fillColor`, материал — отклик на свет), контур и касательные кромки (видимые, невидимые, оба), треугольники, рентген |
| `SdfMesher` | Генератор сетки из SDF: пишет поверхность программы формы в `GpuMesh` — dual contouring на GPU, линии между гранями программы (изломы, касательные кромки, швы): пересечения уточняются по программе, вершина — минимум QEF, острые рёбра и углы остаются острыми; границы — `set()` или вход опубликованных блоков (`Boundaries::Published`) |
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
[Graphics.main.Spheres.atoms]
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
