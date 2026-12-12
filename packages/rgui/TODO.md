# Rgui — TODO

Полный план сборки нативного GUI на `Rgui` до функционального паритета с `Wgui` без костылей, с разделением на **3 независимых агента** по волнам и воротам синхронизации.
Задача снимается и удаляется целиком только после подтверждения выполнения, с записью ровно одной итоговой строки в `CHANGELOG.md`.

## Правила параллельной работы 3 агентов

- Внутри каждой волны каждый файл и каталог принадлежит ровно одному агенту (треки **A**, **B**, **C**).
- Общие точки стыка (`packages/rgui/compose.cpp`, корневой `xmake.lua`, `docs/ru/Dependencies.md`, `config/Startup.toml`) меняются только на **Воротах синхронизации**.
- Если в середине волны не хватает метода в общем контракте (`Rgui.api`, `Rgui.gpu`, `Shell.api`), агент не правит чужой заголовок втихую, а фиксирует запрос к ближайшим Воротам.
- Перед мержем в Ворота: `clang-format -i <свои файлы>`, 0 ошибок валидации `Wgpu`, 0 утечек ресурсов, соблюдение лимитов [Rules.md](../../docs/ru/Rules.md) и `packages/rgui/RULES.md`.

## Решения на подтверждение перед стартом Волны 0

- Общие конфиги (`bars`, `icons`, `layout`, `binds`): общий каталог `config/gui/` или `config/rgui/` с fallback на `config/wgui/`.
- Вынос общих C++-примитивов без дублирования с `Wgui`: `GroupBounds`, `LayeredFiles`, `libs/pty`.
- Внешние зависимости: `RmlUi_SVG` / `lunasvg` для SVG-иконок и `libvterm` для эмулятора терминала.

## Волна 0 — Заморозка контрактов (1 координатор до старта 3 веток)

- [ ] **Контракты `Rgui.api`, `Rgui.gpu`, `Shell.api` и чистка ранних долгов** — заморозить заголовки и структуру `xmake.lua`, чтобы в Волне 1 три агента не пересекались по файлам:
  - [ ] Разделить `Rgui.api` (`ViewAPI`, `PanelHost`, `PanelMeta`, `TitleBarWidgetAPI`, `FloatingViewAPI` без дискового I/O и препроцессора тем) и header-only `Rgui.gpu` (`ExternalTextureAPI`: регистрация и обновление `WGPUTextureView` для GPU-панелей без зависимости остальных панелей от `Wgpu`)
  - [ ] Расширить `Shell.api` (`packages/shell/shell/WindowAPI.hpp`) default no-op методами: `setPointerLock`, `setDecorated`, `startSystemMove`, `startSystemResize`, `minimize`, `openFileDialog`/`saveFileDialog`
  - [ ] Вынести общие header-only утилиты без дублей (`GroupBounds.hpp`, `LayeredFiles.hpp`); убрать `<Lattice/kernel/MetaAccess.hpp>` / `NodeSystem` из `packages/rgui-dock/compose.cpp` и передачу сырого `*native.get()` из `packages/rgui/compose.cpp`
  - [ ] Подготовить подкаталоги в `packages/rgui/xmake.lua` (`rgui/core/*.cpp`, `rgui/shell/*.cpp`, `rgui/ui/*.cpp`, `rgui/ui/views/*.cpp`, `rgui/ui/canvas/*.cpp`), добавить `packages/rgui/RULES.md`, обновить [Dependencies.md](../../docs/ru/Dependencies.md)
  - [ ] **Ворота 0:** `xmake build -y Rgui Rgui-dock Rgui.tests Rgui-dock.tests` и прогон тестов зелёные; 3 агента стартуют от этого коммита

## Волна 1 — Базовые движки (3 независимых трека)

- [ ] **[Агент A] Рендерер `WgpuRenderer`, шрифты, `ThemeSync`, `Host` и `screenshot`** — владение: `packages/rgui/rgui/core/*`, `packages/rgui/shaders/*`, `packages/rgui/assets/*`, `packages/rgui/tests/Renderer_tests.cpp`:
  - [ ] `WgpuRenderer::LoadTexture` для растровых изображений (`stb_image`) и SVG-иконок (`RmlUi_SVG`/`lunasvg` под текущий DPI, режимы `mask`/`currentColor` и цветного изображения)
  - [ ] Stencil buffer (`Depth24PlusStencil8`/`Stencil8`) + `EnableClipMask`/`RenderToClipMask` для `border-radius` + `overflow: hidden`
  - [ ] Стек слоёв и фильтров RmlUi 6.x (`PushLayer`/`CompositeLayers`/`PopLayer`, `CompileFilter`/`RenderShader`): `opacity` групп, `box-shadow`/`drop-shadow`, `backdrop-filter: blur`
  - [ ] Реализация `ExternalTextureAPI` (`Rgui.gpu`) с premultiplied и straight-alpha пайплайнами и безопасным lifecycle при resize/удалении
  - [ ] Действие `Rgui/screenshot <path> [target] [rect]` (offscreen PNG/JPG/BMP/TGA через `stb_image_write`, работает и в headless)
  - [ ] `ThemeSync` с `/Theme` по договорённости (без `add_deps`): `palette/*`, `style/path`, `snippets/paths`, `font`/`font_mono`/`font_size`/`scale`, кириллица и fallback-шрифты, RCSS-препроцессор с `--palette-*` и `standard.rcss`/`compact.rcss`, живой hot-reload
  - [ ] Экономичный frame pacing в `Host::run` (не рендерить статичный UI впустую) + экспорты `tick_ms`, `frame_ms`, `peak_ms`; тесты `Renderer_tests` (0 ошибок/утечек `Wgpu`) + визуальный снимок
- [ ] **[Агент B] Окна `Shell::Glfw`, каталоги (`Locale`/`Icon`/`Bar`) и меню/оверлеи** — владение: `packages/shell/*`, `packages/rgui/rgui/shell/*`, `packages/rgui/tests/ShellUi_tests.cpp`:
  - [ ] Реализация в `Shell::Glfw`: `setPointerLock`, `setDecorated`/frameless, `startSystemMove`/`startSystemResize`, `minimize`, `position`/`size`, кроссплатформенный `platform/FileDialog` (Linux/Windows/macOS)
  - [ ] Слоистые каталоги поверх `Lattice::DocumentIO` и `Lattice::Value` (без `nlohmann/json`): `LocaleCatalog` (`Rgui/locale`, `reload_locales`, читает `config/locales/`), `IconCatalog` (`Rgui/reload_icons`, встроенный базовый набор UI-иконок), `BarCatalog` (`Rgui/reload_bars`, схемы `[window.*]`, `[panel.*]`, `[group.*]`, `[context.*]`)
  - [ ] Компоненты `MenuBar`, каскадный `PopupMenu` (hover без задержки, клавиатура, бинды из `ActionRouter`, удержание в пределах экрана), `ContextMenu` (включая Cut/Copy/Paste/SelectAll для полей ввода)
  - [ ] Слой оверлеев и `FloatingPanel` (якорь, drag за заголовок, запоминание позиции, возврат к якорю, закрытие по Esc/клику вне) + юнит-тесты `ShellUi_tests`
- [ ] **[Агент C] Геометрия `Rgui-dock` и ядро `Rgui.ui` (модель + базовые контролы)** — владение: `packages/rgui-dock/*`, `packages/rgui/rgui/ui/{EventScope,LatticeObserver,RowNavigation,controls/*}`, `packages/rgui/tests/UiControls_tests.cpp`:
  - [ ] `Rgui-dock`: пресеты раскладки через `FileVariants:layout` (`standard`, `wide`, `dual-monitor`, «Сохранить как вариант», сброс `↺`), отказ от захардкоженной раскладки
  - [ ] Полная геометрия `Rgui-dock`: Т-стыки, «вертушки», угловые стыки, модификаторы `Ctrl` (отрыв) и `Shift` (линия через перекрёстки), `snap_px` с авто-созданием `&`-ссылок, `collapsed` (клик/перетягивание/совместное сворачивание), все режимы вкладок/краёв и вычисление пустот `underlay`
  - [ ] `Rgui.ui` ядро: RAII `EventScope`, `LatticeObserver` (`Tree`/`Exports`/`Param`/`Action`/`Table` с батчингом на кадр, строгим выбором без молчаливой неоднозначности и поддержкой `/Units`, `/ParamSettings`, `/Serialization`), `RowNavigation`
  - [ ] Базовые контролы `Rgui.ui`: `Icon`, `Button`/`IconButton`/`GhostButton`, `Switch`, `Checkbox`, `SegmentedControl`, `Chip`, `Select`, `ValueInput`, `NumberDrag` (pointer lock, `Alt`/`Shift`), `NumberSlider` (linear/log), `ColorPicker`; тесты `Rgui-dock.tests` и `UiControls_tests`
- [ ] **Ворота 1 (интеграция):** мерж веток A/B/C → связывание `ThemeSync`, каталогов, меню, оверлеев, мультиоконных действий (`new_window`/`close_window`/`minimize_window`/`maximize_window`/`show_panel`/`open_panel`/`close_panel`/`selected`) и арбитража ввода в `packages/rgui/compose.cpp` и `Stage.cpp` → прогон тестов + `Rgui/screenshot`

## Волна 2 — 3D-вьюпорт, сложные редакторы, мультиоконный DnD и холсты визуализации

- [ ] **[Агент A] `Graphics-rgui` (zero-copy 3D) + GPU-холсты `PlotCanvas` и `GraphCanvas`** — владение: `packages/graphics-rgui/*`, `packages/rgui/rgui/ui/canvas/{PlotCanvas,GraphCanvas}.*`, `packages/rgui/shaders/{Plot,Graph}.wgsl`:
  - [ ] Пакет `Graphics-rgui`: `SceneView` поверх `Graphics::Render` + `TextureTarget` → `ExternalTextureAPI` (0 копий, DPI-ресайз, пауза при скрытой вкладке/свёрнутой группе)
  - [ ] Режимы `underlay` (под пустотами `Rgui-dock`) и панель `scene` с выбором камеры и сцены; маршрутизация курсора, `Focus<InputTargetAPI>` и `pointerLock` для контроллера камеры
  - [ ] `PlotCanvas` (2D GPU-графики на WebGPU: линии/точки, зум/пан, LTTB downsampling, перекрестие, оси/легенда)
  - [ ] `GraphCanvas` (интерактивный граф узлов/рёбер/кластеров с укладкой, зумом/паном и выделением); тесты `Graphics-rgui` и offscreen-тесты холстов
- [ ] **[Агент B] Сложные редакторы и виртуализированные таблицы `Rgui.ui`** — владение: `packages/rgui/rgui/ui/views/*`, `packages/rgui/tests/Views_tests.cpp`:
  - [ ] `ParamField` (все типы Lattice: скаляр, `vec2..4`, `bool`, `string`, `choices`, цвет; `&`-ссылки синим, битые красным, снятие ссылки, всплывающий список `references`, кнопка `↺` с жёлтой подсветкой превью) и `ParamSettingsPopover` (`⚙`)
  - [ ] `ActionButton` (аргументы + `enabledBy`) и `NodePicker`
  - [ ] `VirtualList` и `VirtualTree` (фиксированный пул DOM-строк под видимую область + строка в фокусе)
  - [ ] `TableView` поверх `Lattice::Table` (пул строк, липкая шапка, автоширина колонок, скролл по обеим осям, обновление ячеек без копий на 60 Гц, редактирование контролами, `revertRow` с превью); тест на 10 000 строк и клавиатурную навигацию
- [ ] **[Агент C] Мультиоконный DnD в `Rgui-dock`, вынос `libs/pty` и `TerminalCanvas`** — владение: `packages/rgui-dock/*`, `libs/pty/*`, `packages/rgui/rgui/ui/canvas/TerminalCanvas.*`:
  - [ ] `Rgui-dock` DnD вкладок: перестановка, перенос между группами, зоны предпросмотра сплитов (top/bottom/left/right/center), контекстное меню вкладки, оконные контролы в строке вкладок при `header: false`
  - [ ] Вынос вкладки за край в новое OS-окно (`Rgui::Window`) и перетаскивание между окнами с сохранением узла/состояния (без перезапуска сессий и подписок); сессия переживает закрытие главного окна при живых дочерних
  - [ ] Тайловая клавиатурная навигация между группами и шапкой, режим чистого экрана и быстрое сворачивание всех панелей
  - [ ] Вынести кроссплатформенный `PtySession` (`openpty`/ConPTY) в `libs/pty` (общая библиотека для `Terminal-wgui` и `Terminal-rgui`, без дублирования)
  - [ ] `TerminalCanvas` поверх `libvterm`: моноширинная сетка с палитрой `Theme`, выделение/копирование/вставка, скроллбек, OSC 0/2 заголовки; тесты `Rgui-dock.tests`, `Pty.tests`, `TerminalCanvas`
- [ ] **Ворота 2 (интеграция):** мерж веток A/B/C → сквозная проверка 3D-сцены внутри `Rgui-dock`, переноса вкладок между окнами и всего `Rgui.ui` SDK + `Rgui/screenshot`

## Волна 3 — Прикладные панели-адаптеры `*-rgui` (6 полностью изолированных пакетов)

- [ ] **[Агент A] `Lattice-rgui`** — владение: `packages/lattice-rgui/*`:
  - [ ] Панель `Tree` (`VirtualTree`, `Тип:имя::Реализация`, клавиатура, поиск `Mod+F` с сохранением раскрытия)
  - [ ] Панель `Inspector` (`ParamField`, `ActionButton`, `TableView`, сохранение ветки/дерева/`FileVariants` через нативный `FileDialog`, откат, Undo/Redo `/History`)
  - [ ] Панели `Packages` и `Package`, виджет шапки `TreeSearch` (`TitleBarWidgetAPI`, до 24 результатов)
  - [ ] Конфиги шапок, контекстных меню и локалей пакета + `Lattice-rgui.tests`
- [ ] **[Агент B] `Telemetry-rgui` и `Nodes-rgui`** — владение: `packages/telemetry-rgui/*`, `packages/nodes-rgui/*`:
  - [ ] `Telemetry-rgui`: панель живых графиков поверх `PlotCanvas` с прямым чтением буферов `Telemetry` (плюс задел `StackedPlot`/`Heatmap`/`Interval`) + `Telemetry-rgui.tests`
  - [ ] `Nodes-rgui`: панель графа топологии `Nodes/topology/{domains,links}` поверх `GraphCanvas` с выделением и открытием узла в инспекторе + `Nodes-rgui.tests`
- [ ] **[Агент C] `Journal-rgui`, `Terminal-rgui` и `CLI-rgui`** — владение: `packages/journal-rgui/*`, `packages/terminal-rgui/*`, `packages/cli-rgui/*`:
  - [ ] `Journal-rgui`: панель истории (`VirtualList`, фильтры уровней, `markRead`, `clear`), `FloatingView` уведомлений (`/Journal-rgui/timeout`) и нативные системные уведомления ОС (`platform/Notify`)
  - [ ] `Terminal-rgui`: панель терминала поверх `libs/pty` + `TerminalCanvas`, шапка `new-terminal`/`restart`, сохранение сессии при переносе между окнами
  - [ ] `CLI-rgui`: действие `open(path, group, window)` для запуска `lcli --path <path> --socket <CLI/socket>` в новой вкладке терминала; тесты всех трёх пакетов
- [ ] **Ворота 3 (интеграция):** мерж веток A/B/C → сборка полного набора (`Rgui` + `Rgui-dock` + 7 пакетов `*-rgui`) и запуск единого рабочего пространства без `Wgui` + `Rgui/screenshot`

## Волна 4 — Бенчи, сквозные тесты и финализация

- [ ] **[Агент A] Производительность и сравнительный бенч `Rgui` vs `Wgui`** — владение: `packages/rgui/bench/*`:
  - [ ] Замер на одной сцене (2 вьюпорта 1080p + живой график + инспектор + таблица 10k строк): RAM, CPU%, время старта, p99 кадра, латентность ресайза; устранение узких мест
- [ ] **[Агент B] Интеграционные E2E-тесты и кроссплатформенность** — владение: `packages/rgui/tests/Integration_*`, аудит `platform/`:
  - [ ] Автотесты мультиоконности, переноса вкладок, горячей смены тем/локалей, безопасного отключения пакетов-адаптеров; аудит сборки и поведения на Linux (Wayland/X11), Windows и macOS
- [ ] **[Агент C] Конфиги, аудит `RULES.md` и документация** — владение: `config/*`, `docs/ru/*`, `packages/*-rgui/README.md`:
  - [ ] Дефолтные профили/раскладки/шапки/иконки, проверка пределов `RULES.md` и графа [Dependencies.md](../../docs/ru/Dependencies.md), актуализация [Interface.md](../../docs/ru/plans/Interface.md), [Architecture.md](../../docs/ru/articles/Architecture.md) и README пакетов, финальный визуальный проход `Rgui/screenshot`
