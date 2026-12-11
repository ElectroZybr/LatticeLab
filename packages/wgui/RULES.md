# Правила веб-части `Wgui` и `packages/*-wgui/`

Веб-правила живут отдельно от общих правил C++ ([Rules.md](../../docs/ru/Rules.md)): они обязательны для
`packages/wgui/web/`, всех адаптеров `packages/*-wgui/web/` и их `config/style.css`.

## Архитектура SDK (только дополнение, без переписывания панелей)

1. **`@lattice/sdk`** (`packages/wgui/web/packages/lattice-sdk/`, чистый TypeScript без Vue/DOM) — `LatticeClient`, протокол, бинарный `Channel`, декодер таблиц `Lattice::Table`, конвертер единиц измерения.
2. **`wgui` Panel SDK** (`packages/wgui/web/src/`, импорт `from "wgui"`):
   - реактивные composables: `useTree`, `useNode`, `useParam`, `useAction`, `useTable`, `useTheme`;
   - базовые представления: `<FrameView>`, `<TableView>`, `<ParamField>`, `<ActionButton>`, `<NodePicker>`, `<ChartView>` (`uPlot`);
   - контролы и меню: `<Select>`, `<NumberDrag>`, `<NumberSlider>`, `<ColorSwatch>`, `<ValueInput>`, `<ContextMenu>`, `<FloatingPanel>`, `<MenuPopup>`, `<Icon>`.
3. **`packages/*-wgui/web/`** — только тонкая декларативная композиция поверх примитивов SDK. Сложные визуализации — либо через библиотеку / `<ChartView>`, либо через GPU `FrameSourceAPI` + `<FrameView>`.

**Граница панели адаптера:** панель выбирает, какие экспорты показывать и менять, но только у узлов своих зависимостей (`Lattice-wgui` — любой узел, `Nodes-wgui` — Nodes, `Graphics-wgui` — Graphics). Общие примитивы SDK (`<FrameView>`, `<TableView>`, `<ParamField>`) о содержимом домена не знают; что лежит поверх кадра, решает панель пакета. Правило держится так же строго, как граф модулей.

## Жёсткие пределы

| Что | Предел | Примечание |
| --- | --- | --- |
| Панель `packages/*-wgui/web/*.vue` | **≤ 200 строк** | ориентир 50–150 ([ScenePanel.vue](../graphics-wgui/web/ScenePanel.vue)) |
| Хелпер `packages/*-wgui/web/*.{js,ts}` | **≤ 200 строк** | не более 1 файла-хелпера на панель |
| Стили `packages/*-wgui/config/style.css` | **≤ 80 строк** | только раскладка, **0** жёстких `#hex` |
| Компонент/модуль внутри `Wgui` SDK | **≤ 250 строк** | функция ≤ 40 строк, вложенность ≤ 3 |

Превышение предела означает, что не хватает примитива в `Wgui` SDK (или нужна готовая библиотека), а не исключение в панели.

## Прямые запреты в `packages/*-wgui/`

1. **Никаких сырых вызовов протокола в `.vue`:** не звать напрямую `client.request(...)` и `client.watch(...)` — использовать composables SDK (старые файлы удерживаются в `panel-ratchet.json` без роста).
2. **Никаких самописных Canvas-движков в панелях:** запрещён `getContext("2d")` в `packages/*-wgui/`. Отрисовка — через `<TableView>`, `<ChartView>`, `<FrameView>`, одобренную библиотеку (`xterm`, `cytoscape`, `uPlot`) или C++/WGSL `FrameSourceAPI`.
3. **Никакого `getComputedStyle(...)` в панелях:** цвета и шрифты берутся из `useTheme()` и CSS-токенов.
4. **Никаких жёстких цветов `#hex` в `packages/*-wgui/config/style.css`:** только переменные `Theme` (`var(--bg)`, `var(--text)`, `var(--accent)`, `color-mix()`).
5. **Никакого дублирования `Tree` / `Inspector` внутри панелей:** выбор узла/канала/параметра — `<NodePicker>`, рендер параметров/действий — `<ParamField>` / `<ActionButton>`.
6. **Никаких самописных бинарных протоколов** поверх `DataStreamAPI`, дублирующих `Lattice::Table` или существующие потоки, без явного согласования границы.

## Антипаттерны

- **Плохо:** 400 строк `watch([id, connected, revision])`, `metaGen`, ручной `unwatch[]`, свой поповер-пикер и 2D-канвас с осями в одном `.vue`.
  **Правильно:** вынести недостающий composable/вью в `Wgui` SDK (`≤ 250` строк), а панель собрать в `50–150` строк разметки.
- **Плохо:** чинить «кривой интерфейс» добавлением ещё +500 строк кастомного DnD, ресайзеров и CSS в панель.
  **Правильно:** убрать лишнее, использовать готовые контролы `wgui` и стандартные `Tree`/`Inspector`.

## Проверка

```sh
cd packages/wgui/web
npm run check:panels   # проверяет пределы, запреты и ratchet (также запускается на npm run panels)
npm test               # модульные тесты SDK и check-panels
```

## Известные нарушения (не брать за образец)

Старые файлы ниже написаны до этих правил или до появления нужного примитива в SDK. Они зафиксированы в
[panel-ratchet.json](web/scripts/panel-ratchet.json) с порогом «только вниз» — **не копировать их структуру и
размер в новый код** (для новой панели ориентир — [ScenePanel.vue](../graphics-wgui/web/ScenePanel.vue)):

### В панелях `packages/*-wgui/`

- **Lattice-wgui:** `TableSection.vue` (1282 строки, свой `getContext("2d")`, `getComputedStyle`, `client.*`) и `tableCanvas.js` (471 строка, `getComputedStyle`) — заменяются общим `<TableView>` в SDK; `ParamRow.vue` (556 строк), `PackagesPanel.vue` (403), `InspectorPanel.vue` (306), `TreePanel.vue` (299), `PackagePanel.vue` (237), `packages.js` (243), `UnitPicker.vue` (228), `config/style.css` (512 строк, 1 `#hex`).
- **Nodes-wgui:** `TopologyPanel.vue` (1047 строк, `getComputedStyle`, `client.*`), `graphModel.js` (618 строк), `config/style.css` (184 строки).
- **Telemetry-wgui:** `PlotPanel.vue` (632 строки, свой `getContext("2d")` ×2, `getComputedStyle`, `client.*`) — заменяется на `<ChartView>` (`uPlot`) в SDK.
- **Terminal-wgui:** `TerminalPanel.vue` (398 строк, `getComputedStyle`, `client.*`), `config/style.css` (231 строка).
- **Journal-wgui:** `journalStore.js` (195 строк, 7 вызовов `client.*`) и `config/style.css` (204 строки) — заменяются `useTable` + `<TableView>` в SDK.
- **Сырые вызовы `client.request`/`client.watch`:** временно присутствуют во всех перечисленных панелях, а также в `ScenePanel.vue`, `ActionRow.vue`, `TreeSearch.vue`, `config.js`, `ParamReferences.vue`, `editors.js`, `units.js` до переноса на composables SDK.

### Внутри `packages/wgui/web/` (превышение предела 250 строк на модуль/компонент)

- `src/App.vue` (1887 строк) — требует декомпозиции на отдельные компоненты и модули оболочки.
- `packages/panes/src/stage.ts` (748), `areas.ts` (512); `packages/lattice-sdk/src/client.ts` (438).
- `src/controls/contextMenu.js` (517), `keybinds.js` (320), `FloatingPanel.vue` (307).
- `src/panelFocus.js` (298), `rowNavigation.js` (297), `theme.js` (290), `WorkspaceStage.vue` (283).

