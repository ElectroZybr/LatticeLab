# Graphics: сцена и кадры

Пакет. `compose.cpp` собирает **сцену** — именованную ветку пакета из конфигурации (`[Graphics.main]` в `config/Scene.toml` при `Graphics = true` в `[Packages]`):
объект `Scene`, слоты модели освещения и контроллера камеры и камеру. Что сцена показывает —
сферы, стенки, свет — это дети из каталога пакета, их ставит конфигурация (`config/Scene.toml`).
Кадры сцены рисует тот, кому они нужны: окно Shell вкладывает реализацию `Graphics::WindowFrame`
(`root.compose("Graphics::WindowFrame", "render")`), и она строит под сценой свой вьюпорт. Нет
потребителей — нет рендера. Окно и устройства ввода принадлежат Shell (`require<WindowAPI>`).
Устройство и домены памяти — из ветки [Nodes](../nodes/README.md).
Общая картина — [целевая композиция](../../docs/ru/articles/Pipelines.md).

## Граница

- **Слой:** инфраструктурный пакет.
- **Зависит от:** Shell, Machine, Transfer.wgpu, Wgpu, Lattice; пока также Boundaries.cpu/wgpu и
  ParticleDynamics — известные нарушения слоя в [графе](../../docs/ru/Dependencies.md). Open CASCADE — внешнее
  геометрическое ядро, без его визуализации; типы OCCT используются только внутри построителя геометрии.
- **Подключение:** `Graphics.core` — реализация без runtime, `Graphics` — композиция сцены.
- **Не делает:** не исполняет физику и не меняет состояние симуляции; читает опубликованные версии.

```cpp
BoundaryMesher(Transfer::Input*, GpuMesh&, uint32_t resolution = 128); // вход в host-памяти, меш и GPU живут дольше
void BoundaryMesher::set(const Geometry::Space&, Geometry::Program); // следующая программа, перестройка в update
bool BoundaryMesher::update(); // host: новая версия/точность → build; false, если изменений нет
void BoundaryMesher::build(); // явная перестройка; ошибка геометрии бросает Exception, версии отмечаются после успеха
// MeshData::edges: optional<vector<MeshEdge>>; заданный пустой список означает отсутствие кромок (сфера).
// MeshEdge: два конца, расстояния вдоль кривой, класс Mesh/Sharp/Tangent; никаких нормалей для силуэта.
```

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
│   ├── BoundaryMesher:generator             поверхность и каркас программы формы; param resolution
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
| корень `graphics/` | Базовые инструменты: обёртки над wgpu (`RenderPipeline`, `RenderPass`, `RenderLayout`, `Surface`), сцена и кадр (`Scene`, `Viewport`, `Render`, `FrameTarget`, `SceneObject`), материал и освещение (`Material`, `LightingModel`), данные отображения (`GpuMesh`, `BoundaryMesher`, `SphereKinds`), контроллеры |
| `renderers/` | Операции отрисовки (`SphereRenderer`, `MeshRenderer`) и их реализации (`ImpostorSpheres`, `ShadedMesh`): шейдер, layout, bindings, draw |
| `objects/` | Объекты сцены: `Camera`, `Light`, `Spheres`, `MeshObject`; данные — от владельца выше, реализация отрисовки — назначенная |
| `shaders/` (корень пакета) | WGSL отрисовки и численной `ImplicitSurface`; `lighting/` — модели освещения |

Включения: `<graphics/objects/Spheres.hpp>`, внутри папки — `"Spheres.hpp"`.

| Класс | Назначение |
|---|---|
| `Scene` | Мир: объекты, свет и его буфер, `RenderLayout`, контроллер камеры |
| `Viewport` | Вид сцены: область (`ViewportArea`) и камера; uniform камеры и свет сцены — bind group 0 всех программ объектов |
| `Render` | Кадр цели по вызову: курсор и контроллер, `update()` контроллеров, `render()` вьюпортов по слоям, present; цель и depth |
| `FrameTarget` | Куда рисует `Render`: `SurfaceTarget` — поверхность окна, `TextureTarget` — своя текстура (CopySource, TextureBinding) |
| `SceneObject` | Всё, что рисуется: transform и `render(pass, ViewState)` |
| `Spheres` | Сферы опубликованных частиц: центры (колонки x, y, z), виды частиц и таблица видов — три `Transfer::Input` |
| `MeshObject` | Сетка (`GpuMesh`) со стилем `MeshStyle`: поверхность (`fillColor`, материал — отклик на свет), единый каркас, треугольники, рентген |
| `BoundaryMesher` | Программа формы → поверхности и геометрический каркас через Open CASCADE; для `smooth` — численная поверхность и пересечения уровней исходных формул. Вход — `set()` или опубликованные блоки `Boundaries::Published`; силуэта и искусственных швов нет |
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

## Поверхность и каркас границ

`BoundaryMesher` читает исходную программу формы. Для обычных примитивов, булевых операций, `rounded`,
`inflated` и `shell` строится B-rep: аналитические участки, обрезанные кромки и их связность. Уровни `Round` и
`Shell` распространяются по выражению, поэтому геометрия соответствует формуле SDF, а не скруглению готового
результата CAD. Триангуляция Open CASCADE и линии используют одни вершины на границах участков; нормали каждой
грани свои. Параметр `resolution` задаёт допуск стрелы прогиба: длинная сторона `Space / resolution²`.

Каркас включает острые кромки и границы гладкого сопряжения участков. `edges` — общая галка, не меняющая
выбранный режим `edgeMode`: `visible` — только видимые; `hidden-dashed` — видимые сплошные, скрытые пунктиром;
`hidden-solid` — все одинаковыми сплошными линиями. Цвет `edgeColor` и толщина `edgeWidth` общие для всех
кромок и обоих видов видимости; `dashLength` относится только к пунктиру. Силуэт и параметрические швы
исключены: у сферы каркас пуст, у цилиндра — две окружности торцов. `creaseAngle` отбирает угловые рёбра обычных
треугольных мешей, но не меняет класс известных геометрических кромок.

`surface` задаёт вид поверхности (`shaded` — со светом, `flat` — заливка, `none` — без поверхности).
`renderer` — внутренний выбор реализации отрисовки, сейчас единственная — `Shaded`; инспектор скрывает
параметры выбора с одним уже выбранным вариантом. При появлении альтернативы выбор снова виден.
`cullBack`, `xray` и `xrayOpacity` находятся в конце списка параметров.

Штрих продолжает расстояние вдоль кривой. Сегмент, пересекающий ближнюю плоскость камеры, обрезается.
Ширина интерполируется в экранных координатах; глубина поверхности учитывает наклон и ширину линии.
`hidden-solid` рисует весь каркас без проверки видимости; без поверхности ему не нужен проход её глубины.

`smooth` сохраняет исходную полиномиальную формулу. Её поверхность строит численная `ImplicitSurface` на GPU
(разрешение — число ячеек вдоль длинной стороны), а кромки — пересечения уровней формул: аналитически, где
возможно, иначе адаптивно с уточнением на исходных функциях. Они обрезаются итоговым выражением и собираются
в цепочки с допуском. Точность численной поверхности ограничена сеткой; этот путь не даёт точности B-rep.
Искусственные крышки, появившиеся при ограничении бесконечной формы `Space`, не становятся стенками или кромками.

Open CASCADE ищется через CMake; если системного ядра нет, локальный рецепт xmake собирает только модули
FoundationClasses, ModelingData и ModelingAlgorithms. Визуализация OCCT не используется.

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
