<script setup>
import { computed, onMounted, onUnmounted, reactive, ref, watch, watchEffect } from "vue";
import { DockviewVue, getPanelData, themeAbyss } from "dockview-vue";
import { loadPanels, panels, panelsLoaded, PanelMinimum } from "./registry.js";
import WindowFrame from "./WindowFrame.vue";
import PanelTab from "./PanelTab.vue";
import { client } from "./client.js";
import { createAreaDock } from "./areaDock.js";
import { watchInput } from "./input.js";
import { isAreaText } from "./areas.js";
import { createCollapse } from "./collapse.js";
import { decodeGrid, decodeWindow, defaultEdge, encodeGrid, encodeWindow, holeIdOf, isHole } from "./gridText.js";
import { useClient } from "./useClient.js";
import { themeWindow } from "./theme.js";

// Colors live in style.css as overrides of this theme's variables, so they follow a panel into its own window.
const theme = { ...themeAbyss, name: "lattice", dndOverlayBorder: "2px solid var(--accent)", dndTabIndicator: "line" };

const state = useClient();
const api = ref(null);
const dragging = ref(false);
const areaMode = ref(false);
const stage = ref(null);
const mainWindow = window;
const MinimumWindowWidth = 420;
const MinimumWindowHeight = 320;
const Unplaced = -1e9;
let nextId = 1;
let composed = false;
let loadingPanels = null;
let arranging = false;
let tabStyles = {};
// The opened windows by name and how many empty places every window has, the main one too.
const popouts = reactive(new Map());
const gaps = reactive(new Map());
const windowOfGap = new Map();
let nextGap = 1;
const savedPopouts = new Map();
const MainWindow = "main";
const FloatingBorder = 2;
let saveTimer = 0;
const SaveDelayMs = 400;
const ResizeWaitMs = 500;
const HoleMinimum = 40;

const connection = computed(() => {
  if (state.value.error) return { online: false, text: state.value.error };
  if (!state.value.connected) return { online: false, text: "Нет связи" };
  return { online: true, text: `Runtime · ${state.value.nodes.length}` };
});

// A panel is a node of the runtime tree; the view opens at once and leaves if the node is refused.
function open(component, position, target) {
  if (areaMode.value && (target ?? window) === window && !position) {
    const empty = areaDock.freePlace();
    if (empty) return areaDock.openIn(empty, component);
    const active = api.value.activeGroup;
    if (active && !isHole(active.panels[0]?.id ?? "")) position = { referenceGroup: active };
  }
  const name = `${component}-${nextId++}`;
  const place = target && groupIn(target);
  const panel = api.value.addPanel({
    id: name,
    title: panels[component].title,
    component,
    minimumWidth: PanelMinimum.width,
    minimumHeight: PanelMinimum.height,
    ...(position ? { position } : place ? { position: { referenceGroup: place } } : {}),
  });
  client.request("addPanel", { name, kind: component }).catch((failure) => {
    console.warn("panel was not created", failure.message);
    panel.api.close();
  });
  return panel;
}

function panelOptions(name, kind, options) {
  return { id: name, title: panels[kind]?.title ?? kind, component: kind, minimumWidth: PanelMinimum.width, minimumHeight: PanelMinimum.height, ...options };
}

function createAreaPanel(kind, options) {
  const name = `${kind}-${nextId++}`;
  const panel = api.value.addPanel(panelOptions(name, kind, options));
  client.request("addPanel", { name, kind }).catch((failure) => {
    console.warn("panel was not created", failure.message);
    panel.api.close();
  });
  return panel;
}

const areaDock = createAreaDock({
  dock: () => api.value,
  stage: () => stage.value,
  styles: () => tabStyles,
  restyle: styleTabs,
  createPanel: createAreaPanel,
  showPanel: (name, options) => api.value.addPanel(panelOptions(name, kindOf(name), options)),
  onChange: () => scheduleSave(),
  onGaps: (count) => (count ? gaps.set(MainWindow, count) : gaps.delete(MainWindow)),
});

const collapse = createCollapse({ dock: () => api.value, styles: () => tabStyles, restyle: styleTabs, removeGap, addGap: addGapBeside, insertGap });

function styleTabs(group, tabs, edge = defaultEdge(tabs)) {
  const previous = tabStyles[group.id];
  if (previous) group.element.classList.remove(`tabs-${previous.tabs}`, `tabs-edge-${previous.edge}`);
  tabStyles[group.id] = { tabs, edge };
  group.element.classList.add(`tabs-${tabs}`, `tabs-edge-${edge}`);
  group.api.setHeaderPosition(edge);
  group.header.hidden = tabs === "none";
}

// The first group of a window that can take a panel.
function groupIn(target) {
  return api.value.groups.find((group) => !isHole(group.panels[0]?.id ?? "") && windowOfGroup(group) === target);
}

function windowOfGroup(group) {
  const { location } = group.api;
  if (location.type === "floating" && areaMode.value) return window;
  return location.type === "popout" ? location.getWindow() : location.type === "grid" ? window : null;
}

function nameOfWindow(target) {
  return target === window ? MainWindow : [...popouts].find(([, opened]) => opened === target)?.[0];
}

function countGap(id, name) {
  windowOfGap.set(id, name);
  gaps.set(name, (gaps.get(name) ?? 0) + 1);
}

// An empty place of the grid: it shows what lies under the window, can be split, but takes no tabs.
function addGap(name, position) {
  const id = `${holeIdOf(name)}-n${nextGap++}`;
  countGap(id, name);
  const { group } = api.value.addPanel({ id, title: "", component: "hole", ...(position ? { position } : {}) });
  dressHole(group);
  return group;
}

function addGapBeside(group, direction) {
  const name = nameOfWindow(windowOfGroup(group));
  if (!name) return null;
  const gap = addGap(name, { referenceGroup: group, direction });
  scheduleSave();
  return gap;
}

// Between two columns the public api has no place to put a group: it can only split one of them. Popouts keep their own tree.
function insertGap(path, neighbour) {
  if (neighbour.api.location.type !== "grid") return null;
  const place = api.value.component.createGroupAtLocation(path, HoleMinimum);
  const gap = addGap(MainWindow, { referenceGroup: place });
  scheduleSave();
  return gap;
}

function removeGap(group) {
  const panel = group.panels.find((candidate) => isHole(candidate.id));
  if (!panel) return;
  forgetGap(panel.id);
  panel.api.close();
  scheduleSave();
}

function forgetGap(id) {
  const name = windowOfGap.get(id);
  windowOfGap.delete(id);
  const count = (gaps.get(name) ?? 1) - 1;
  if (count > 0) gaps.set(name, count);
  else gaps.delete(name);
}

function restoreGaps(name, views) {
  for (const view of views) if (isHole(view)) countGap(view, name);
}

function dressHole(group) {
  group.api.setConstraints({ minimumWidth: HoleMinimum, minimumHeight: HoleMinimum });
  group.element.classList.add("background-hole");
  group.header.hidden = true;
  group.locked = true;
}

function composeGroup(description, placed) {
  const { id, side, beside, size, tabs = "standard", edge, panels: names = [] } = description;
  const known = names.filter((name) => panels[name]);
  if (!known.length) return null;
  const first = open(known[0], side ? { direction: side, ...(placed[beside] ? { referenceGroup: placed[beside] } : {}) } : undefined);
  for (const name of known.slice(1)) open(name, { referenceGroup: first.group });
  if (id) placed[id] = first.group;
  const fromSide = tabs === "icons" && (side === "left" || side === "right") ? side : undefined;
  styleTabs(first.group, tabs, edge ?? fromSide);
  // The size is applied once every neighbour exists: the grid redistributes space on each split.
  return size ? () => first.api.setSize(side === "above" || side === "below" ? { height: size } : { width: size }) : null;
}

function clearGaps() {
  gaps.clear();
  windowOfGap.clear();
}

function compose(composition) {
  clearGaps();
  addGap(MainWindow);
  const placed = {};
  const resizes = (composition.group ?? []).map((group) => composeGroup(group, placed));
  resizes.forEach((resize) => resize?.());
}

function kindOf(name) {
  return state.value.panels.find((panel) => panel.name === name)?.kind ?? name.replace(/-\d+$/, "");
}

function panelStates(names) {
  const entries = names.map((name) => {
    if (isHole(name)) return [name, { id: name, contentComponent: "hole", title: "" }];
    const kind = kindOf(name);
    return [name, { id: name, contentComponent: kind, title: panels[kind]?.title ?? kind, minimumWidth: PanelMinimum.width, minimumHeight: PanelMinimum.height }];
  });
  return Object.fromEntries(entries);
}

function firstGroupId(entry) {
  if (entry.data) return entry.data.id;
  let node = entry.grid.root;
  while (node.type === "branch") node = node.data[0];
  return node.data.id;
}

// A floating group is "left top width height <grid text>".
function encodeFloating(entry) {
  const { left = 0, top = 0, width, height } = entry.position;
  // Dockview reports the box with its border and takes back the size without it.
  const inner = (size) => Math.round(size) - FloatingBorder;
  return `${Math.round(left)} ${Math.round(top)} ${inner(width)} ${inner(height)} ${encodeWindow(entry, tabStyles)}`;
}

function decodeFloating(text, context, names) {
  const [left, top, width, height, ...rest] = text.split(" ");
  const decoded = decodeWindow(rest.join(" "), context);
  names.push(...decoded.views);
  return { ...(decoded.data ? { data: decoded.data } : { grid: decoded.grid }), position: { left: +left, top: +top, width: +width, height: +height } };
}

function placement(window) {
  return window.x === Unplaced ? { left: 0, top: 0 } : { left: window.x, top: window.y };
}

function decodePopout(window, context, names) {
  context.holeId = holeIdOf(window.name);
  const decoded = decodeWindow(window.grid, context);
  restoreGaps(window.name, decoded.views);
  names.push(...decoded.views);
  for (const view of decoded.views) savedPopouts.set(view, window);
  return {
    ...(decoded.data ? { data: decoded.data } : { grid: decoded.grid }),
    url: popoutUrl,
    gridReferenceGroup: window.reference || undefined,
    position: { ...placement(window), width: window.width || MinimumWindowWidth, height: window.height || MinimumWindowHeight },
  };
}

function restore(main) {
  clearGaps();
  const context = { next: 0, styles: {}, holeId: holeIdOf(MainWindow) };
  const decoded = decodeGrid(main.grid, context);
  restoreGaps(MainWindow, decoded.views);
  const names = [...decoded.views];
  const floatingGroups = main.floating.map((text) => decodeFloating(text, context, names));
  const popoutGroups = state.value.windows
    .filter((window) => window.name !== MainWindow && window.grid)
    .map((window) => decodePopout(window, context, names));
  api.value.fromJSON({ grid: decoded.grid, panels: panelStates(names), floatingGroups, popoutGroups });

  tabStyles = { ...context.styles };
  for (const group of api.value.groups) {
    const style = tabStyles[group.id];
    if (!style) continue;
    styleTabs(group, style.tabs, style.edge);
    collapse.adopt(group, style.collapsed);
  }
  for (const hole of api.value.panels.filter((panel) => isHole(panel.id))) dressHole(hole.group);
  const alive = new Set(state.value.panels.map((panel) => panel.name));
  for (const panel of [...api.value.panels]) if (!isHole(panel.id) && !alive.has(panel.id)) panel.api.close();
  const shown = new Set(api.value.panels.map((panel) => panel.id));
  for (const name of alive) if (!shown.has(name)) client.request("removePanel", { name }).catch(() => {});
  const numbers = api.value.panels.map((panel) => Number(panel.id.split("-").at(-1))).filter(Number.isFinite);
  nextId = Math.max(0, ...numbers) + 1;
}

// Opened windows keep their grids; the main window starts empty and gets its areas after them.
function restoreAreaPopouts() {
  const context = { next: 0, styles: {} };
  const names = [];
  const popoutGroups = state.value.windows.filter((window) => window.name !== MainWindow && window.grid).map((window) => decodePopout(window, context, names));
  if (!popoutGroups.length) return;
  const { clientWidth: width, clientHeight: height } = stage.value;
  api.value.fromJSON({ grid: { root: { type: "branch", data: [], size: height }, width, height, orientation: "HORIZONTAL" }, panels: panelStates(names), floatingGroups: [], popoutGroups });
  tabStyles = { ...context.styles };
  for (const group of api.value.groups) if (tabStyles[group.id]) styleTabs(group, tabStyles[group.id].tabs, tabStyles[group.id].edge);
  for (const hole of api.value.panels.filter((panel) => isHole(panel.id))) dressHole(hole.group);
}

function arrangeAreas(composition, main) {
  clearGaps();
  const alive = new Set(state.value.panels.map((panel) => panel.name));
  if (main?.grid && isAreaText(main.grid)) {
    restoreAreaPopouts();
    areaDock.restore(main.grid, alive);
    const shown = new Set(api.value.panels.map((panel) => panel.id));
    for (const name of alive) if (!shown.has(name)) client.request("removePanel", { name }).catch(() => {});
    const numbers = api.value.panels.map((panel) => Number(panel.id.split("-").at(-1))).filter(Number.isFinite);
    nextId = Math.max(0, ...numbers) + 1;
    return;
  }
  for (const name of alive) client.request("removePanel", { name }).catch(() => {});
  areaDock.compose(composition, panels);
}

function arrange() {
  arranging = true;
  const { composition, windows } = state.value;
  const main = windows.find((window) => window.name === MainWindow);
  areaMode.value = Boolean(composition.areas);
  if (areaMode.value) {
    try {
      arrangeAreas(composition, main);
    } catch (failure) {
      console.warn("saved areas were not restored", failure);
      api.value.clear();
      tabStyles = {};
      areaDock.compose(composition, panels);
    }
    finishArranging();
    return;
  }
  try {
    if (main?.grid) restore(main);
    else compose(composition);
  } catch (failure) {
    console.warn("saved layout was not restored", failure);
    api.value.clear();
    tabStyles = {};
    compose(composition);
  }
  finishArranging();
}

// Dockview reports layout changes a little later, and arranging is not the user's edit; windows open one after another.
function finishArranging() {
  api.value.popoutRestorationPromise.finally(() => setTimeout(() => (arranging = false), SaveDelayMs));
}

// The grid shrinks by proportions and minimums, so it is built at the size it was saved for.
function restoreMainWindow(saved) {
  const size = saved?.width && saved?.height ? { width: saved.width, height: saved.height } : {};
  const position = saved && saved.x !== Unplaced ? { x: saved.x, y: saved.y } : {};
  window.wguiWindow?.restore({ ...position, ...size, state: saved?.state });
  const resized = size.width && (size.width !== window.innerWidth || size.height !== window.innerHeight);
  if (!window.wguiWindow || !(resized || (saved && saved.state !== "normal"))) return Promise.resolve();
  return new Promise((resolve) => {
    window.addEventListener("resize", resolve, { once: true });
    setTimeout(resolve, ResizeWaitMs);
  });
}

function trackWindow(name, target) {
  target.wguiWindow?.onState((windowState) => client.request("setWindow", { name, state: windowState }).catch(() => {}));
}

function setWindow(name, windowState) {
  client.request("setWindow", { name, state: windowState }).catch((failure) => console.warn("window was not saved", failure.message));
}

function nameOfPopout(entry) {
  const target = windowOfGroup(api.value.getGroup(firstGroupId(entry)));
  return [...popouts].find(([, opened]) => opened === target)?.[0];
}

function saveLayout() {
  if (!areaMode.value) collapse.expandMoved();
  const layout = api.value.toJSON();
  if (areaMode.value) setWindow(MainWindow, { grid: areaDock.text(), floating: [] });
  else setWindow(MainWindow, { grid: encodeGrid(layout.grid, tabStyles), floating: (layout.floatingGroups ?? []).map(encodeFloating) });
  const written = new Set([MainWindow]);
  for (const entry of layout.popoutGroups ?? []) {
    const name = nameOfPopout(entry);
    if (!name) continue;
    written.add(name);
    setWindow(name, { grid: encodeWindow(entry, tabStyles), reference: entry.gridReferenceGroup ?? "" });
  }
  for (const { name } of state.value.windows) if (!written.has(name)) client.request("removeWindow", { name }).catch(() => {});
}

function scheduleSave() {
  if (arranging) return;
  clearTimeout(saveTimer);
  saveTimer = setTimeout(saveLayout, SaveDelayMs);
}

function resetLayout() {
  clearTimeout(saveTimer);
  arranging = true;
  for (const { name } of state.value.panels) client.request("removePanel", { name }).catch(() => {});
  for (const { name } of state.value.windows) if (name !== MainWindow) client.request("removeWindow", { name }).catch(() => {});
  setWindow(MainWindow, { grid: "", floating: [] });
  api.value.clear();
  tabStyles = {};
  if (areaMode.value) areaDock.compose(state.value.composition, panels);
  else compose(state.value.composition);
  finishArranging();
}

// The layout names panels by kind, so it waits until every package's panels are known.
watch(
  () => state.value.panelSets,
  (sets) => {
    if (sets && !loadingPanels) loadingPanels = loadPanels(sets);
  },
  { immediate: true },
);

watch(
  [api, () => state.value.composition, panelsLoaded],
  ([ready, composition, loaded]) => {
    if (!ready || !composition || !loaded || composed) return;
    composed = true;
    // The zones along the window border would take a tab that its own strip does not accept.
    ready.onWillShowOverlay((event) => {
      if (event.kind === "edge" && overTabStrip(event.nativeEvent)) event.preventDefault();
      markTabStripEnd(event);
    });
    // Only the panels return to the main window: the empty places go with the window.
    ready.onWillClosePopoutWindow(({ window: closing }) => {
      const name = [...popouts].find(([, opened]) => opened === closing)?.[0];
      if (!name) return;
      for (const [id, owner] of [...windowOfGap]) {
        if (owner !== name) continue;
        forgetGap(id);
        api.value.panels.find((panel) => panel.id === id)?.api.close();
      }
      popouts.delete(name);
      if (areaMode.value) setTimeout(() => areaDock.adoptStrays());
    });
    ready.onDidAddPopoutGroup(({ group, window: opened }) => {
      // The name outlives the run, unlike the group id: it is what the saved position is found by.
      if (areaMode.value) areaDock.poppedOut(group);
      const saved = savedPopouts.get(group.panels[0]?.id);
      const name = saved?.name ?? `popout-${crypto.randomUUID().slice(0, 8)}`;
      popouts.set(name, opened);
      themeWindow(opened);
      opened.wguiWindow?.setName(name);
      if (saved) opened.wguiWindow?.restore({ state: saved.state });
      watchDrags(opened.document);
      watchInput(opened);
      collapse.watchSashes(opened.document);
      trackWindow(name, opened);
    });
    restoreMainWindow(state.value.windows.find((candidate) => candidate.name === MainWindow)).then(() => {
      arrange();
      ready.onDidLayoutChange(scheduleSave);
      if (areaMode.value) {
        ready.onWillDrop((event) => areaDock.willDrop(event));
        ready.onDidRemoveGroup((group) => areaDock.groupRemoved(group));
        stageObserver = new ResizeObserver(() => areaDock.resized());
        stageObserver.observe(stage.value);
      }
      ready.onDidRemovePanel((panel) => {
        if (!arranging && !isHole(panel.id)) client.request("removePanel", { name: panel.id }).catch(() => {});
      });
      trackWindow(MainWindow, window);
      watchEffect(() => {
        for (const [name, opened] of popouts) {
          opened.document.body.classList.toggle("layered", gaps.has(name));
          opened.document.body.classList.toggle("dragging", dragging.value);
        }
      });
      window.wguiWindow?.show();
    });
  },
  { immediate: true },
);

const popoutUrl = new URL("popout.html", location.href).href;

function watchDrags(target) {
  Object.entries(listeners).forEach(([name, listener]) => target.addEventListener(name, listener, true));
}

function unwatchDrags(target) {
  Object.entries(listeners).forEach(([name, listener]) => target.removeEventListener(name, listener, true));
}

// The window takes the size of the panel. Drags start in every window, so each one reports them.
function popOut(item) {
  const bounds = (item.element ?? item.group.element).getBoundingClientRect();
  const titlebar = parseFloat(getComputedStyle(document.documentElement).getPropertyValue("--titlebar-height"));
  const position = {
    left: window.screenX + bounds.left,
    top: window.screenY + bounds.top,
    width: Math.max(bounds.width, MinimumWindowWidth),
    height: Math.max(bounds.height + titlebar, MinimumWindowHeight),
  };
  api.value.addPopoutGroup(item, { popoutUrl, position });
}

// A window-wide drop target wide enough to hit, not the library's 10 pixels.
const rootDropZone = { activationSize: { type: "pixels", value: 28 }, size: { type: "percentage", value: 25 } };

const tabKinds = { standard: "Обычные", segments: "Сегменты", title: "Заголовок", icons: "Иконки" };
const tabEdges = { top: "Сверху", bottom: "Снизу", left: "Слева", right: "Справа" };

// A collapsed group keeps the tabs its strip needs until it opens again.
function tabMenu({ group }) {
  const standard = areaMode.value
    ? ["popout", "separator", "close", "closeOthers", "separator", ...Object.entries({ left: "слева", right: "справа", top: "сверху", bottom: "снизу" }).map(([side, label]) => ({ label: `Пустое место ${label}`, action: () => areaDock.splitEmpty(group, side) }))]
    : ["float", "popout", "maximize", "separator", "close", "closeOthers"];
  const current = tabStyles[group.id] ?? { tabs: "standard", edge: "top" };
  if (current.collapsed) return standard;
  const item = (label, chosen, tabs, edge) => ({ label: `${chosen ? "✓ " : "\u2003"}${label}`, action: () => applyTabs(group, tabs, edge) });
  return [
    ...standard,
    "separator",
    ...Object.entries(tabKinds).map(([tabs, label]) => item(label, tabs === current.tabs, tabs, current.edge)),
    "separator",
    ...Object.entries(tabEdges).map(([edge, label]) => item(label, edge === current.edge, current.tabs, edge)),
  ];
}

function applyTabs(group, tabs, edge) {
  styleTabs(group, tabs, edge);
  scheduleSave();
}

// The empty center passes the pointer to the background, except while a panel is dragged there.
// Dockview has no gesture for leaving the window: a tab released outside it becomes a window.
// Wayland may not report the pointer leaving, so the last position at the very border counts too.
const EdgeMargin = 2;
// The free part of a tab strip takes a tab at its end, so it shows the same line as between two tabs.
function markTabStripEnd(event) {
  const { body } = event.nativeEvent.target.ownerDocument;
  const edge = event.kind === "header_space" ? tabStyles[event.group?.id]?.edge : null;
  body.classList.toggle("strip-end-across", event.kind === "header_space" && (edge === "left" || edge === "right"));
  body.classList.toggle("strip-end-along", event.kind === "header_space" && !(edge === "left" || edge === "right"));
}

const overTabStrip = (event) => Boolean(event.target?.closest?.(".dv-tabs-and-actions-container"));
let draggedPanel = null;
let outside = false;
let dropped = false;
let nearEdge = false;

function startDrag() {
  dragging.value = true;
  outside = dropped = nearEdge = false;
  // Listeners run in the capture phase: Dockview fills the transfer only after this one returns.
  setTimeout(() => (draggedPanel = getPanelData()?.panelId ?? null));
}

const windowOf = (event) => event.target?.ownerDocument?.defaultView ?? window;
const heightOf = (view) => view.document.documentElement.clientHeight;

function trackPosition(event) {
  const view = windowOf(event);
  const { clientX: x, clientY: y } = event;
  nearEdge = x < EdgeMargin || y < EdgeMargin || x > view.innerWidth - EdgeMargin || y > heightOf(view) - EdgeMargin;
  outside = false;
}

function stopDragging() {
  dragging.value = false;
  areaDock.hovered.value = null;
  for (const view of [window, ...popouts.values()]) view.document.body.classList.remove("strip-end-across", "strip-end-along");
}

function endDrag(event) {
  stopDragging();
  const view = windowOf(event);
  const beyond = event.clientX < 0 || event.clientY < 0 || event.clientX > view.innerWidth || event.clientY > heightOf(view);
  const released = !dropped && (outside || nearEdge || beyond);
  const panel = released && draggedPanel ? api.value.panels.find((candidate) => candidate.id === draggedPanel) : null;
  draggedPanel = null;
  const aloneInWindow = panel?.group.api.location.type === "popout" && panel.group.size === 1;
  if (panel && !aloneInWindow) popOut(panel);
}

const leaveWindow = (event) => {
  if (!event.relatedTarget) outside = true;
};
// A tab that moved has lost its element, and the dragend of a removed element never reaches the document.
const markDropped = () => {
  dropped = true;
  setTimeout(stopDragging);
};
// Pointer events do not arrive during a drag, so one arriving means the drag is over.
const clearStaleDrag = () => dragging.value && stopDragging();

const listeners = { dragstart: startDrag, dragover: trackPosition, dragleave: leaveWindow, drop: markDropped, dragend: endDrag, pointermove: clearStaleDrag };
let unwatchSashes = null;
let stageObserver = null;
const followCtrl = (event) => (areaDock.tearing.value = event.ctrlKey);
const releaseCtrl = () => (areaDock.tearing.value = false);
onMounted(() => {
  watchInput(window);
  window.addEventListener("keydown", followCtrl, true);
  window.addEventListener("keyup", followCtrl, true);
  window.addEventListener("blur", releaseCtrl);
  watchDrags(document);
  unwatchSashes = collapse.watchSashes(document);
});
onUnmounted(() => {
  window.removeEventListener("keydown", followCtrl, true);
  window.removeEventListener("keyup", followCtrl, true);
  window.removeEventListener("blur", releaseCtrl);
  unwatchDrags(document);
  unwatchSashes?.();
  stageObserver?.disconnect();
});
</script>

<template>
  <main class="workspace" :class="{ layered: gaps.has(MainWindow), dragging, 'areas-mode': areaMode }">
    <WindowFrame
      :target="mainWindow"
      :name="MainWindow"
      main
      :ready="Boolean(api)"
      :show-underlay="gaps.has(MainWindow)"
      :connection="connection"
      @open="open($event, undefined, mainWindow)"
      @reset="resetLayout"
    />
    <section ref="stage" class="stage" @pointerdown.capture="areaMode && areaDock.holdGroups($event)">
      <DockviewVue class="dock" :theme="theme" dnd-strategy="html5" :dnd-edges="areaMode ? false : rootDropZone" :popout-url="popoutUrl" :get-tab-context-menu-items="tabMenu" @ready="api = $event.api">
        <template v-for="(panel, kind) in panels" #[`panel-${kind}`]="{ api: view }">
          <div class="wgui-panel" :data-wgui-package="panel.packageName" :data-wgui-panel="kind">
            <component :is="panel.view" :panel="view.id" />
          </div>
        </template>
        <template #panel-hole><div /></template>
        <template #watermark><span /></template>
        <template #defaultTab="{ api: tab }">
          <PanelTab :api="tab" :icon="panels[tab.component]?.icon" @toggle="areaMode ? areaDock.toggle(tab.group, $event) : collapse.toggle(tab.group, $event)" />
        </template>
        <template #rightHeaderActions="{ group }">
          <button v-if="group.api.location.type !== 'popout'" class="header-action" title="В отдельное окно" aria-label="Открыть группу в отдельном окне" @click="popOut(group)">⧉</button>
        </template>
      </DockviewVue>
      <div v-if="areaMode" class="area-layer" :class="{ resizing: areaDock.held.value }">
        <div
          v-for="empty in areaDock.empties.value"
          :key="empty.id"
          class="area-empty"
          :class="{ over: areaDock.hovered.value === empty.id }"
          :style="{ left: `${empty.x}px`, top: `${empty.y}px`, width: `${empty.w}px`, height: `${empty.h}px` }"
          @dragover.prevent="areaDock.hovered.value = empty.id"
          @dragleave="areaDock.hovered.value = null"
          @drop.prevent="areaDock.dropInto(empty)"
        />
        <div
          v-for="line in areaDock.dividers.value"
          :key="`${line.axis}|${line.pos}|${line.start}`"
          class="area-divider"
          :class="line.axis"
          :style="line.axis === 'x' ? { left: `${line.pos}px`, top: `${line.start}px`, height: `${line.end - line.start}px` } : { top: `${line.pos}px`, left: `${line.start}px`, width: `${line.end - line.start}px` }"
        />
        <div
          v-for="chain in areaDock.sashes.value"
          :key="areaDock.sashKey(chain)"
          class="area-sash"
          :class="[chain.axis, { held: areaDock.isHeld(chain) }]"
          :style="chain.axis === 'x' ? { left: `${chain.pos - 2}px`, top: `${chain.start}px`, height: `${chain.end - chain.start}px` } : { top: `${chain.pos - 2}px`, left: `${chain.start}px`, width: `${chain.end - chain.start}px` }"
          title="Тянуть — двигать край · Ctrl — оторвать подсвеченные панели · Shift — через стыки"
          @pointerdown="areaDock.startSash(chain, $event)"
        />
        <div
          v-for="corner in areaDock.corners.value"
          :key="`${corner.x.pos},${corner.y.pos}`"
          class="area-corner"
          title="Тянуть — двигать обе линии"
          :style="{ left: `${corner.x.pos - 5}px`, top: `${corner.y.pos - 5}px` }"
          @pointerdown="areaDock.startCorner(corner, $event)"
        />
      </div>
    </section>
    <Teleport v-for="[name, target] in popouts" :key="name" :to="target.document.body">
      <WindowFrame
        :target="target"
        :name="name"
        ready
        :show-underlay="gaps.has(name)"
        @open="open($event, undefined, target)"
        @return="target.close()"
      />
    </Teleport>
  </main>
</template>
