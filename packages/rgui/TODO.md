# Rgui — TODO

План сборки нативного GUI на `Rgui` до паритета с `Wgui` для **3 независимых агентов** (треки **A / B / C**).
Архитектура, дерево и ориентировочные контракты — [DESIGN.md](DESIGN.md); жёсткие лимиты строк и запреты — [RULES.md](RULES.md).
Задача снимается и удаляется целиком только после подтверждения выполнения, с записью ровно одной итоговой строки в `CHANGELOG.md`.

## Волна 0 — Фундамент, ядро и контракты *(1 координатор до старта 3 веток)*

- [x] **`Exports::alias` в `../Lattice` (≤ 200) и `Serialization` (≤ 80)** — динамические экспорты-алиасы для меню, шапок и пользовательских панелей ([DESIGN.md §4](DESIGN.md#4-спецификация-exportsalias-ядро-lattice--serialization)):
  - [x] `../Lattice`: `Export::alias` (в свободном байте выравнивания), `ExportLink::boundArgs`, флаг узла `allowAliases`, `ExportsView::addAlias`/`removeAlias`, проксирование чтения/записи/вызова/правил с защитой от циклов
  - [x] Тесты в `../Lattice/tests/ExportLinks_tests.cpp` (256/256 passed; бенч `Lattice.bench Exports` — по запросу)
  - [x] `packages/serialization`: создание/отложенное связывание (`scope.links`), сохранение и смена вариантов для алиасов на узлах с `allowAliases` + тесты в `Serialization.tests` (43/43 passed)
- [x] **Абстрактный `Actions` (чистый минус) и `Shell` → `WindowManager`** ([DESIGN.md §5A–B](DESIGN.md#5-ориентировочные-c-api-контракты)):
  - [x] `Actions`: чисто абстрактный `ActionRouter` (TSV-таблица через `Serialization`, без окон/мыши/клавиш и без встроенных биндов; `config/actions/standard.tsv` в корневом `config/`), удаление `BindsLoader` (−180) + тест TSV-загрузки `axis`/`axis2` (5/5 passed)
  - [x] Переименование `Shell` → `WindowManager` (`packages/window-manager/window-manager/`, `WindowManager.api`, `WindowManager.core`, `WindowManager`, обновление `Dependencies.md`, `Graphics`, `Rgui`, `Startup.toml`): один общий `WindowInput` на хост (удаление `GlfwKeyboard`/`GlfwMouse`), мультиоконные `Window:*`, `FrameAPI::processEvents`, default no-op расширения `WindowAPI` (`focused`, `setPointerLock`, `setDecorated`, `startSystemMove`/`Resize`, `minimize`, `openFileDialog`/`saveFileDialog`)
  - [x] Перевести `Wgui` на общий `/Actions` (один `PageInput` на хост `Bridge`, без дубля `ActionRouter`/`BindsLoader`; 33/33 passed)
- [x] **Контракты `Rgui.api` + `Rgui.gpu` (≤ 150) и чистка `Rgui` / `Rgui-dock`**:
  - [x] Вынести `Theme`-препроцессор из `ViewAPI.hpp`; оставить в `Rgui.api` чистые `ViewAPI`, `PanelHost`, `FloatingViewAPI`, в `Rgui.gpu` — `ExternalTextureAPI` (107 LoC)
  - [x] Убрать `Rgui::Host` (цикл ведёт `WindowManager`), убрать `<Lattice/kernel/MetaAccess.hpp>`/`NodeSystem` из `Rgui-dock`, выровнять имена каталогов (`window-manager/window-manager`, `rgui-dock/rgui-dock`, плоский `rgui/rgui/`), перенести стили/шаблоны из `assets/` в `config/` с послойным резолвом
- [x] **Ворота 0:** `xmake require -f -y lattice`, сборка `Actions WindowManager Rgui Rgui-dock` + прогон всех тестов + проверка `wc -l`; 3 агента стартуют от этого коммита

## Волна 1 — Базовые движки *(3 независимых трека)*

- [x] **[Агент A] `Rgui.core`: `WgpuRenderer`, шрифты, `ThemeSync`, `Stage` и `screenshot`** — владение: `packages/rgui/rgui/{WgpuRenderer,RmlRuntime,Stage,ThemeStyle,SystemInterface}.*`, `packages/rgui/shaders/*`, `packages/rgui/config/*`, `packages/rgui/tests/Renderer_tests.cpp`:
  - [x] `WgpuRenderer::LoadTexture` для растровых изображений (`stb_image`) и SVG-иконок (`lunasvg` под текущий DPI, режимы `mask`/`currentColor` и цветной)
  - [x] Stencil buffer (`Depth24PlusStencil8`) + `EnableClipMask`/`RenderToClipMask` (`border-radius` + `overflow: hidden`)
  - [x] Слои и фильтры RmlUi 6.x (`PushLayer`/`CompositeLayers`/`PopLayer`, `CompileFilter`/`RenderShader`): `opacity`, `drop-shadow`, `backdrop-filter: blur`, `linear`/`radial`/`conic` gradients
  - [x] Реализация `ExternalTextureAPI` (`Rgui.gpu`: `Opaque`/`Straight`/`Premultiplied` пайплайны, безопасный lifecycle при resize/удалении)
  - [x] Действие `Rgui/screenshot <path> [target] [rect]` (offscreen PNG/JPG/BMP/TGA, работает в headless)
  - [x] `ThemeSync` с `/Theme` (без `add_deps`): C++ `ThemeTokens` без парсинга `color-mix()`, кэш исходных `.css` в памяти, общий скомпилированный `StyleSheetContainer` на все `Stage`, `standard.css`/`compact.css`, шрифты (`font`/`font_mono`/`font_size`/`scale`, кириллица и fallback)
  - [x] Умный frame pacing в `Stage`/`Runtime` (не перерисовывать статичный UI) + метрики `tick_ms`/`frame_ms`/`peak_ms`; тесты `Renderer_tests` (0 ошибок/утечек `Wgpu`) + визуальный снимок
- [x] **[Агент B] `WindowManager::Glfw`, `Locale`/`Icons` и `Menu`/`FloatingPanel`** — владение: `packages/window-manager/*`, `packages/rgui/rgui/shell/*`, `packages/rgui/tests/ShellUi_tests.cpp`:
  - [x] Реализация в `WindowManager::Glfw`: `focused`, `setPointerLock`, `setDecorated`/frameless, `startSystemMove`/`Resize`, `minimize`, `position`/`size`, кроссплатформенный `platform/FileDialog` (Linux/Windows/macOS) + `WindowManager::Platform`
  - [x] `LocaleCatalog` (`Rgui/locale`, `reload`, читает `config/locales/`) и `IconCatalog` (`Rgui/reload_icons`, встроенный набор базовых UI-иконок) — без `nlohmann/json` и без `poll()` ФС
  - [x] Единый узел-контейнер `ExportGroup` с `allowAliases()` + общий рендерер для `MenuBar`, каскадного `PopupMenu`, шапок панелей и `ContextMenu` (ПКМ) (рисует `Action`, `bool`, `choices`, числа, подгруппы и встроенные `ViewAPI`, хоткеи из `/Actions/binds`, hover/клавиатура, удержание в границах экрана)
  - [x] Слой оверлеев и `FloatingPanel` (якорь, drag за заголовок, запоминание позиции, возврат к якорю, закрытие по Esc/клику вне) + тесты `ShellUi_tests`
- [x] **[Агент C] Геометрия `Rgui-dock` (≤ 220) и ядро `Rgui.ui`** — владение: `packages/rgui-dock/*`, `packages/rgui/rgui/ui/{EventScope,RowNavigation,controls/*}`, `packages/rgui/tests/UiControls_tests.cpp`:
  - [x] `Rgui-dock`: компактный движок геометрии прямоугольников `[0..1]` с `&`-ссылками, вертушками, Т-стыками, углами, `Ctrl` (отрыв), `Shift` (линия), `snap_px`, `collapsed`, всеми режимами вкладок/краёв и вычислением `UnderlayRegion` (bbox видимых пустот при непрозрачных панелях, полный размер при прозрачности/`blur`, `{0, 0}` без пустот); пресеты раскладки — штатные варианты `Serialization` (без `Layout.cpp`)
  - [x] `Rgui.ui` ядро: единый RAII `EventScope` (в `Rgui.api`), `RowNavigation`, прямые подписки на dirty-флаги `ExportsView` (без зеркал дерева)
  - [x] Базовые контролы `Rgui.ui`: `Icon`, `Button`/`IconButton`/`GhostButton`, `Switch`, `Checkbox`, `SegmentedControl`, `Chip`, `Select`, `ValueInput` (с `/Units`), `NumberDrag` (pointer lock, `Alt`/`Shift`, `/ParamSettings`), `NumberSlider` (linear/log), `ColorPicker`; тесты `Rgui-dock.tests` и `UiControls_tests`
- [x] **Ворота 1 (интеграция):** мерж веток A/B/C → связывание `ThemeSync`, каталогов, меню, оверлеев, действий `Rgui` (`show_panel`/`open_panel`/`close_panel`/`selected`/`screenshot`) и `WindowManager` (`new_window`/`close_window`/`minimize_window`/`maximize_window`) в `compose.cpp` и `Stage.cpp` → `wc -l` аудит + тесты + визуальный `Rgui/screenshot`

## Волна 2 — 3D-вьюпорт, редакторы/таблицы, мультиоконный DnD и холсты *(3 независимых трека)*

- [ ] **[Агент A] `Graphics-rgui` (≤ 300) + `PlotCanvas` и `GraphCanvas` (≤ 600)** — владение: `packages/graphics-rgui/*`, `packages/rgui/rgui/ui/canvas/{PlotCanvas,GraphCanvas}.*`, `packages/rgui/shaders/Plot.wgsl`:
  - [ ] `Graphics-rgui`: `SceneView` поверх `Graphics::Render` + `TextureTarget` → `ExternalTextureAPI` (единый путь для вкладки `scene` и `underlay`, 0 копий, DPI-ресайз, пауза при скрытии), оптимизация обрезанного `underlay` через `UnderlayRegion` + `Viewport::cropRect` (2D sub-frustum сдвиг в `Graphics::Viewport`, ~10 строк), оверлей выбора камеры и сцены, маршрутизация курсора/`Focus<InputTargetAPI>`/`pointerLock`
  - [ ] `PlotCanvas` (≤ 350, `Plot.wgsl` + `ExternalTextureAPI`: линии/точки, зум/пан, LTTB downsampling, перекрестие, оси/легенда)
  - [ ] `GraphCanvas` (≤ 250, кастомный `Rml::Element` поверх `WgpuRenderer`: узлы/рёбра/группы кластеров, укладка, зум/пан, выделение) + тесты `Graphics-rgui` и холстов
- [ ] **[Агент B] `Rgui.ui/views`: редакторы параметров и виртуализированные таблицы (≤ 600)** — владение: `packages/rgui/rgui/ui/views/*`, `packages/rgui/tests/Views_tests.cpp`:
  - [ ] `ParamField` (все типы Lattice, `&`-ссылки синим/красным, снятие ссылки, список `references`, `↺` с жёлтым превью, `⚙` `ParamSettingsPopover`), `ActionButton` (аргументы + `enabledBy`), `NodePicker` — всё напрямую поверх `ExportsView` без зеркал
  - [ ] `VirtualList` и `VirtualTree` (пул видимых RmlUi-строк напрямую по `TreeView`)
  - [ ] `TableView` поверх `Lattice::Table`: пул видимых обычных RmlUi-строк со штатным RCSS, липкая шапка, автоширина колонок, скролл по обеим осям, редактирование ячеек теми же контролами, `revertRow` с превью + тест на 10 000 строк и клавиатурную навигацию
- [ ] **[Агент C] `Rgui-dock` DnD/мультиокно (≤ 330) + `libs/pty` (≤ 250) + `TerminalCanvas` (≤ 300)** — владение: `packages/rgui-dock/*`, `libs/pty/*`, `packages/rgui/rgui/ui/canvas/TerminalCanvas.*`:
  - [ ] `Rgui-dock` DnD вкладок (перестановка, перенос между группами, зоны сплита, контекстное меню вкладки, оконные контролы в строке вкладок при `header: false`), вынос вкладки в новое `WindowManager::Window` и перенос между окнами с сохранением узла/состояния, перенос осиротевших вкладок при смене варианта раскладки, тайловая навигация клавиатурой, чистый экран и быстрое сворачивание
  - [ ] Вынести `PtySession` (`openpty`/ConPTY) в `libs/pty` (общая база для `Terminal-wgui` и `Terminal-rgui`)
  - [ ] `TerminalCanvas` поверх `libvterm`: моноширинная сетка с палитрой `Theme`, выделение/копирование/вставка, скроллбек, OSC 0/2 заголовки + тесты `Rgui-dock.tests`, `Pty.tests`, `TerminalCanvas`
- [ ] **Ворота 2 (интеграция):** мерж веток A/B/C → проверка 3D-сцены внутри `Rgui-dock`, выноса вкладок между окнами и всего `Rgui.ui` → `wc -l` аудит + тесты + `Rgui/screenshot`

## Волна 3 — Прикладные пакеты-адаптеры `*-rgui` *(6 изолированных пакетов)*

- [ ] **[Агент A] `Lattice-rgui` (≤ 500)** — владение: `packages/lattice-rgui/*`:
  - [ ] Панели `Tree` (`VirtualTree`, `Тип:имя::Реализация`, поиск `Mod+F`), `Inspector` (`ParamField`, `ActionButton`, `TableView`, сохранение через `FileDialog`, откат, Undo/Redo `/History`), `Packages`, `Package` и виджет шапки `TreeSearch` + `Lattice-rgui.tests`
- [ ] **[Агент B] `Telemetry-rgui` (≤ 200) и `Nodes-rgui` (≤ 200)** — владение: `packages/telemetry-rgui/*`, `packages/nodes-rgui/*`:
  - [ ] `Telemetry-rgui`: панель живых графиков поверх `PlotCanvas` с прямым чтением буферов `Telemetry` (задел `StackedPlot`/`Heatmap`/`Interval`) + `Telemetry-rgui.tests`
  - [ ] `Nodes-rgui`: панель топологии `Nodes/topology/{domains,links}` поверх `GraphCanvas` с выделением в инспекторе + `Nodes-rgui.tests`
- [ ] **[Агент C] `Journal-rgui` (≤ 250) и `Terminal-rgui` (≤ 200)** — владение: `packages/journal-rgui/*`, `packages/terminal-rgui/*`:
  - [ ] `Journal-rgui`: панель истории (`VirtualList`, фильтры, `markRead`, `clear`), `FloatingView` уведомлений (`/Journal-rgui/timeout`) и нативные системные уведомления (`platform/Notify`)
  - [ ] `Terminal-rgui`: панель терминала поверх `libs/pty` + `TerminalCanvas`, шапка `ExportGroup` с `allowAliases()` (`new-terminal`, `restart`, запуск `lcli` через `Exports::alias` и `&/CLI/socket` без отдельного `CLI-rgui`) + тесты обоих пакетов
- [ ] **Ворота 3 (интеграция):** мерж веток A/B/C → сборка полного набора (`WindowManager` + `Rgui` + `Rgui-dock` + 6 пакетов `*-rgui`) и запуск рабочего пространства без `Wgui` → `wc -l` аудит + `Rgui/screenshot`

## Волна 4 — Бенчи, сквозные тесты и финализация

- [ ] **[Агент A] Производительность и бенч `Rgui` vs `Wgui`** — владение: `packages/rgui/bench/*`:
  - [ ] Замер на одной сцене (2 вьюпорта 1080p + живой график + инспектор + таблица 10k строк): RAM, CPU%, время старта, p99 кадра, латентность ресайза; устранение узких мест по профайлеру
- [ ] **[Агент B] Интеграционные E2E-тесты и кроссплатформенность** — владение: `packages/rgui/tests/Integration_*`, аудит `platform/`:
  - [ ] Автотесты мультиоконности, переноса вкладок, горячей смены тем/локалей, безопасного отключения пакетов; аудит Linux (Wayland/X11), Windows и macOS
- [ ] **[Агент C] Конфиги, аудит `RULES.md` и документация** — владение: `config/*`, `docs/ru/*`, `packages/*-rgui/README.md`:
  - [ ] Дефолтные конфиги (TSV-бинды, пресеты раскладок, меню на `Exports::alias`), полный аудит `wc -l` по [RULES.md](RULES.md), актуализация `Dependencies.md`, `Interface.md`, `Architecture.md` и README пакетов, финальный `Rgui/screenshot`
