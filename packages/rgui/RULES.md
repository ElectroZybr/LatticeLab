# Правила разработки `Rgui` и `packages/*-rgui/`

Обязательны для всех пакетов нативного GUI (`Rgui`, `Rgui-dock`, `WindowManager`, `*-rgui`) и дополняют общие правила [docs/ru/Rules.md](../../docs/ru/Rules.md). Архитектура и контракты — в [DESIGN.md](DESIGN.md), волновой план — в [TODO.md](TODO.md).

## Жёсткий бюджет строк (LoC budget)

Считаются **все файлы реализации** (`.hpp`, `.cpp`, `.wgsl`, `.rcss`), **без `tests/`**.

> **Правило стопа:** превышение лимита подсистемы — **жёсткий стоп**. Запрещено молча пробивать лимит или размазывать костыль по множеству мелких файлов. При приближении к потолку агент обязан остановиться, упростить или обобщить решение, либо обратиться к человеку за разрешением расширить лимит с конкретной аргументацией причины.

| Подсистема / пакет | Лимит (строк) | Состав и разбивка |
| --- | ---: | --- |
| `../Lattice` (дельта `Exports::alias`) | **≤ 200** | `alias` в `Export`/`Exports`/`ExportsView`/`Composition`, `allowAliases`, `boundArgs` |
| `Serialization` (дельта) | **≤ 80** | Чтение, сохранение и смена вариантов для alias-экспортов |
| `Actions` (дельта `EventInput` − `BindsLoader`) | **≤ 150** | `EventInput` (~110), TSV-бинды; удаление `BindsLoader` (−180) даёт чистый минус |
| `WindowManager` (`Shell` → `WindowManager`) | **≤ 550** | `WindowAPI`/`FrameAPI`/`WindowEvent`, мультиоконный `WindowSystem`, `GlfwWindow` (без `GlfwKeyboard`/`GlfwMouse`), `platform/FileDialog` |
| `Rgui.api` + `Rgui.gpu` | **≤ 150** | Только чистые заголовки контрактов (`ViewAPI`, `PanelHost`, `FloatingViewAPI`, `ExternalTextureAPI`) |
| `Rgui.core` | **≤ 1 400** | `WgpuRenderer` + WGSL (≤ 650), `Stage` + `Runtime` + `Screenshot` (≤ 300), `ThemeSync` + `.rcss` (≤ 200), `Locale`/`Icons` + `Menu`/`Popup`/`FloatingPanel` (≤ 250) |
| `Rgui-dock` | **≤ 550** | Движок геометрии с вертушками/снаппингом/`collapsed`/`underlay` (≤ 220), `Dock` + DnD + вынос в окна + клавиатура (≤ 330) |
| `Rgui.ui` | **≤ 1 200** | `EventScope` + `RowNavigation` (≤ 150), базовые контролы (≤ 450), `ParamField` + `ParamSettingsPopover` + `ActionButton` + `NodePicker` (≤ 350), `VirtualList`/`VirtualTree`/`TableView` (≤ 250) |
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
6. **Никаких жёстких `#hex`-цветов в панелях и их `.rcss`** — только токены палитры из `ThemeSync` (`var(--bg)`, `var(--text)`, `var(--accent)`, …).
7. **Никаких per-window `GlfwKeyboard` / `GlfwMouse` / `PageInput`** — один `EventInput` на хост (`WindowManager` или `Wgui`).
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
