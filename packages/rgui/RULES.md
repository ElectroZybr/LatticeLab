# Правила разработки `Rgui` и `packages/*-rgui/`

Обязательны для всех пакетов нативного GUI (`Rgui`, `Rgui-dock`, `WindowManager`, `*-rgui`) и дополняют общие правила [docs/ru/Rules.md](../../docs/ru/Rules.md). Архитектура и контракты — в [DESIGN.md](DESIGN.md), волновой план — в [TODO.md](TODO.md).

## Жёсткий бюджет строк (LoC budget)

Считаются **все файлы реализации** (`.hpp`, `.cpp`, `.wgsl`, `.css`), **без `tests/`**.

> **Правило стопа:** превышение лимита подсистемы — **жёсткий стоп**. Запрещено молча пробивать лимит или размазывать костыль по множеству мелких файлов. При приближении к потолку агент обязан остановиться, упростить или обобщить решение, либо обратиться к человеку за разрешением расширить лимит с конкретной аргументацией причины.

| Подсистема / пакет | Лимит (строк) | Состав и разбивка |
| --- | ---: | --- |
| `../Lattice` (дельта `Exports::alias`) | **≤ 230** | `alias` в `Export`/`Exports`/`ExportsView`/`Composition`, `allowAliases`, `boundArgs` (факт Волны 0: +230) |
| `Serialization` (дельта) | **≤ 80** | Чтение, сохранение и смена вариантов для alias-экспортов (факт: +60) |
| `Actions` (дельта: удаление `BindsLoader` + `compose.cpp`) | **≤ 0 (минус)** | Чисто абстрактный `ActionRouter` (TSV-таблица без окон/мыши/клавиш); удаление `BindsLoader` (−180) даёт чистый минус |
| `WindowManager` (`Shell` → `WindowManager`) | **≤ 1 700** | `WindowAPI`/`FrameAPI`/`WindowEvent`/`WindowInput` (один на хост), мультиоконный `WindowSystem`, `GlfwWindow` + `platform/` (включая `FileDialog`; база Волны 0: 1 434, дельта Волны 1: +246) |
| `Rgui.api` + `Rgui.gpu` | **≤ 160** | Только чистые заголовки контрактов (`ViewAPI`, `PanelHost`, `FloatingViewAPI`, `ExternalTextureAPI`, единый `EventScope`) |
| `Rgui.core` | **≤ 2 900** | `WgpuRenderer` + WGSL (≤ 1 250, с растром/SVG/stencil/слоями/фильтрами/градиентами/`ExternalTextureAPI`/`captureToFile`), `Stage` + `Runtime` + `RmlRuntime` + `InputMap` (≤ 750), `ThemeSync` + `.css` (≤ 550), `rgui/shell` (`Locale`/`Icons` + `Menu`/`Popup`/`FloatingPanel`, ≤ 600 — согласовано в Волне 1) |
| `Rgui-dock` | **≤ 1 450** | Движок геометрии с вертушками/снаппингом/`collapsed`/`underlay` (`GroupBounds`, ≤ 220), `Dock` + `compose.cpp` + `dock.css` (база Волны 1: 1 373) |
| `Rgui.ui` | **≤ 1 350** | `ExportWatch` + `RowNavigation` (≤ 150), базовые контролы + `controls.css` (≤ 650), `ParamField` + `ParamSettingsPopover` + `ActionButton` + `NodePicker` (≤ 350), `VirtualList`/`VirtualTree`/`TableView` (≤ 250) |
| `Rgui.ui/canvas` | **≤ 900** | `PlotCanvas` + `Plot.wgsl` (≤ 350), `GraphCanvas` на `Rml::Element` (≤ 250), `TerminalCanvas` на `libvterm` (≤ 300) |
| `libs/pty` | **≤ 250** | Вынос `PtySession` (`Posix` + `Windows`) из `Terminal-wgui` |
| `Graphics-rgui` | **≤ 300** | `SceneView` поверх `TextureTarget` → `ExternalTextureAPI` (`scene` + `underlay`), оверлей камеры, ввод |
| `Lattice-rgui` | **≤ 500** | `Tree` (≤ 120), `Inspector` (≤ 160), `Packages` + `Package` (≤ 120), `TreeSearch` (≤ 100) |
| `Telemetry-rgui` | **≤ 200** | Панель графиков поверх `PlotCanvas` + прямое чтение буферов `Telemetry` |
| `Nodes-rgui` | **≤ 200** | Панель топологии поверх `GraphCanvas` + чтение `Nodes/topology/{domains,links}` |
| `Journal-rgui` | **≤ 250** | Панель истории + `FloatingView` уведомлений + `platform/Notify` |
| `Terminal-rgui` | **≤ 200** | Панель терминала поверх `libs/pty` + `TerminalCanvas` + `open`/`restart` |

Внутри файлов действуют общие пределы [docs/ru/Rules.md](../../docs/ru/Rules.md#внутри-класса): функция **≤ 40 строк**, вложенность **≤ 3**, класс **≤ ~200 строк**.

## Прямые запреты

1. **Никаких зеркал дерева и кэшей значений.** Контролы и панели читают `TreeView`, `ExportsView` и `Lattice::Table` напрямую; подписки держат только dirty-флаг.
2. **Никаких внутренних заголовков ядра** (`<Lattice/kernel/MetaAccess.hpp>`, `NodeSystem`) в `Rgui`, `Rgui-dock` и адаптерах `*-rgui`.
3. **Никаких самописных DSL и парсеров поверх конфига:** никакого `BarCatalog` (меню — узлы с `allowAliases()` и `Exports::alias`), никакого `FileVariants:layout` / `Layout.cpp` (пресеты раскладки — штатные варианты `Serialization`), никакого `BindsLoader` (бинды — TSV-таблица `ActionRouter`).
4. **Никакого `poll()` файловой системы в цикле кадров.** Локали, иконки и стили загружаются на старте и обновляются по явным действиям `reload_*`.
5. **Никакого `nlohmann/json` в `Rgui` и `*-rgui`** — только `Lattice::Value` и `Lattice::DocumentIO`.
6. **Никаких жёстких `#hex`-цветов в панелях и их `.css`** — только токены палитры из `ThemeSync` (`var(--bg)`, `var(--text)`, `var(--accent)`, …).
7. **Никаких per-window `GlfwKeyboard` / `GlfwMouse`** — один `WindowInput` на хост `WindowManager` (и один `PageInput` на хост `Wgui`). `Actions` остаётся абстрактным и не знает об окнах, мыши и клавиатуре.
8. **Никакого рисования `Graphics` напрямую в swapchain `Stage`** — и вкладка `scene`, и `underlay` идут по единому пути `TextureTarget` → `ExternalTextureAPI`.
9. **Никаких кастомных 2D-рендереров таблиц в обход RCSS без замера профайлером** — `TableView` строится на виртуализированном пуле обычных RmlUi-строк и тех же контролах, что и обычные экспорты.
10. **Никаких ручных `RemoveEventListener` в панелях** — все RmlUi-подписки только через RAII `EventScope`.

## Параллельная работа 3 агентов и Ворота синхронизации

- Внутри волны каждый файл и каталог принадлежит **ровно одному агенту** (треки **A**, **B**, **C** из [TODO.md](TODO.md)).
- Общие файлы (`packages/rgui/compose.cpp`, корневой `xmake.lua`, `docs/ru/Dependencies.md`, `config/Startup.toml`) меняются **только на Воротах синхронизации**.
- Если в середине волны не хватает метода в общем контракте (`Rgui.api`, `Rgui.gpu`, `WindowManager.api`), агент не правит чужой заголовок, а фиксирует запрос к ближайшим Воротам.
- **Обязательный чеклист каждых Ворот синхронизации:**
  1. Проверка фактических строк `wc -l` по таблице лимитов выше.
  2. `clang-format -i <изменённые файлы>`.
  3. Сборка с `-y` и прогон всех затронутых `*.tests` с **0 ошибок валидации `Wgpu`** и **0 утечек ресурсов**.
  4. Визуальная проверка кадра через `Rgui/screenshot` (открыть и посмотреть глазами).
