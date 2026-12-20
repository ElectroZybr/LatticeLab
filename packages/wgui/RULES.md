# Правила веб-части `Wgui` и `packages/*-wgui/`

Веб-правила живут отдельно от общих правил C++ ([Rules.md](../../docs/ru/Rules.md)): они обязательны для
`packages/wgui/web/`, всех адаптеров `packages/*-wgui/web/` и их `config/style.css`.

## Архитектура SDK

Принципы и целевой API — [проект GUI](../../docs/ru/articles/GUI.md#панельный-sdk), ход переноса — [TODO](TODO.md).
Здесь — только то, что есть в коде.

1. **`@lattice/sdk`** (`packages/wgui/web/packages/lattice-sdk/`, строгий TypeScript без Vue/DOM) — `LatticeClient`, протокол, бинарный `Channel`, zero-copy декодер окна `Lattice::Table` (`decodeTableColumns`, `decodeTableWindow`).
2. **`wgui` Panel SDK** (`packages/wgui/web/src/panel/`, импорт `from "wgui"`), строгий TypeScript. Возвращают реактивные объекты, подписки живут с компонентом:
   - `useNode(filter)`, `useChild(parent, filter)` — единственный подходящий узел зеркала дерева; несколько кандидатов — `error` с их путями; `useNodes(filter, parent?)` — список подходящих узлов; `useTree()` — зеркало дерева (`nodes`, `pending`, `pathOf`, `choose`);
   - `useParam<T>(node, name)` — `id`, `value`, `rules`, `error`, `set()`; `useAction(node, name)` — `ready`, `invoke()`; `useNodeExports(node, reloadKey?)` — описание и живые экспорты узла; `useChildExports(parent, filter, kind, name)` — экспорты дочерних узлов;
   - `useTable(node, name, { first, count, hz })` — окно именованной таблицы узла: `columns`, `rows`, `records`, `total`, `error`;
   - `usePanel()` — `id`, узел `Panel`, `title` и `status` вкладки; `useSelection()` — выбранный узел;
   - `useCssTheme(root, read)` — чтение CSS-переменных темы с троттлингом и проверкой видимости; `useTerminalStream(options)` — байтовый поток терминала; `useDataStream(options)` — бинарный поток `DataStreamAPI` панели;
   - компоненты `<FrameView>`, `<ParamField>`, `<ActionButton>`, `<TableView>`, `<ChartView>` (`uPlot`), `<GraphView>` (`cytoscape`), `<NodePicker>`, `<Select>`, `<FloatingPanel>`, `<Icon>`.
3. **`packages/*-wgui/web/`** — только тонкая декларативная композиция поверх SDK на TypeScript (`panels.ts`, `<script setup lang="ts">`). Сложные визуализации — через одобренную библиотеку или GPU `FrameSourceAPI` + `<FrameView>`.

Состояние панели: то, что переживает перенос и перезапуск, — параметр узла (`useParam`); то, что показывает
оболочка (заголовок, статус вкладки), — `usePanel()`; остальное — локальные `ref` компонента. Глобальных
`reactive` в модулях панелей, `localStorage` и своих копий дерева нет.

**Граница панели адаптера:** панель выбирает, какие экспорты показывать и менять, но только у узлов своих зависимостей (`Lattice-wgui` — любой узел, `Nodes-wgui` — Nodes, `Graphics-wgui` — Graphics). Общие примитивы SDK (`<FrameView>`, `useTable`) о содержимом домена не знают; что лежит поверх кадра, решает панель пакета. Правило держится так же строго, как граф модулей.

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
3. **Никакого `getComputedStyle(...)` в панелях:** цвета и шрифты берутся из CSS-токенов темы и `paletteColors()`.
4. **Никаких жёстких цветов `#hex` в `packages/*-wgui/config/style.css`:** только переменные `Theme` (`var(--bg)`, `var(--text)`, `var(--accent)`, `color-mix()`).
5. **Никакого дублирования `Tree` / `Inspector` внутри панелей:** настройки узла показывает инспектор `Lattice-wgui` (`useSelection().select(id)`); общие поля и выбор узлов бери из SDK (`<NodePicker>`, `<ParamField>`, `<ActionButton>`).
6. **Никаких самописных бинарных протоколов** поверх `DataStreamAPI`, дублирующих `Lattice::Table` или существующие потоки, без явного согласования границы.
7. **Никакого JavaScript в новом коде:** `panels.ts`, `<script setup lang="ts">`, хелперы `.ts` (метрика `javascript`).
8. **Никакого `client` и `useClient`:** узлы — `useNode`/`useChild`, экспорты — `useParam`/`useAction`/`useTable`; своё состояние панели — по таблице выше (метрика `legacyClient`).

## Антипаттерны

- **Плохо:** 400 строк `watch([id, connected, revision])`, `metaGen`, ручной `unwatch[]`, свой поповер-пикер и 2D-канвас с осями в одном `.vue`.
  **Правильно:** вынести недостающий composable/вью в `Wgui` SDK (`≤ 250` строк), а панель собрать в `50–150` строк разметки.
- **Плохо:** чинить «кривой интерфейс» добавлением ещё +500 строк кастомного DnD, ресайзеров и CSS в панель.
  **Правильно:** убрать лишнее, использовать готовые контролы `wgui` и стандартные `Tree`/`Inspector`.

## Проверка

```sh
cd packages/wgui/web
npm run check:panels   # проверяет пределы, запреты и ratchet для *-wgui и packages/wgui/web/src/panel/ (также на npm run panels)
npm test               # модульные тесты SDK и check-panels
npm run typecheck      # vue-tsc: SDK и панели на TypeScript
```

## Известные нарушения (не брать за образец)

Старые файлы ниже написаны до этих правил или до появления нужного примитива в SDK. Они зафиксированы в
[panel-ratchet.json](web/scripts/panel-ratchet.json) с порогом «только вниз» — **не копировать их структуру и
размер в новый код** (для новой панели ориентир — [ScenePanel.vue](../graphics-wgui/web/ScenePanel.vue)):

### В панелях `packages/*-wgui/`

- **Lattice-wgui:** `config/style.css` (155 строк — 5 панелей в одном пакете).
- Все `.vue`/`.ts` файлы всех `*-wgui` пакетов и CSS всех остальных панелей в пределах правил; `client` и `useClient` удалены из модуля `wgui`.

### Внутри `packages/wgui/web/` (превышение предела 250 строк на модуль/компонент)

- `packages/panes/src/stage.ts` (805), `areas.ts` (512); `packages/lattice-sdk/src/client.ts` (451).
- `src/controls/contextMenu.js` (519), `keybinds.js` (321), `FloatingPanel.vue` (307).
- `src/panelFocus.js` (302), `rowNavigation.js` (316), `theme.js` (290), `WorkspaceStage.vue` (298).

