<script setup>
import { computed, nextTick, onMounted, onUnmounted, provide, reactive, ref, shallowReactive, watch, watchEffect } from "vue";
import { DockviewVue, getPanelData, themeAbyss } from "dockview-vue";
import { floatingViews, loadViews, panels, panelsLoaded, PanelMinimum, panelStatuses, panelTitles, setPanelRevealer, titleBarWidgets } from "./registry.js";
import WindowFrame from "./WindowFrame.vue";
import PanelHeaderBar from "./PanelHeaderBar.vue";
import PanelTab from "./PanelTab.vue";
import AreaLayer from "./AreaLayer.vue";
import ContextMenu from "./controls/ContextMenu.vue";
import { activeContextMenu, closeContextMenu, isContextMenuOpen, isEditableElement, openContextMenu, watchContextMenu } from "./controls/contextMenu.js";
import { syncRouterBinds, watchWebKeybinds } from "./controls/keybinds.js";
import { client } from "./client.js";
import { createAreaDock } from "./areaDock.js";
import { watchInput } from "./input.js";
import {
  findActivePanelElement,
  focusGroupHeader,
  focusPanelElement,
  focusWindowHeader,
  headerDirectionAction,
  headerEdgeOf,
  headerItemsOf,
  headerNavigationAction,
  pickCyclicTarget,
  pickDirectionalTarget,
  rememberPanelFocus,
  resolveHistoryStack,
  stepWindowHeader,
  triggerPanelSearch,
  windowHeaderTarget,
} from "./panelFocus.js";
import { areaSides, inferAreaLinks, updateAreaLinks } from "./areaLinks.js";
import { scaleAreas } from "./areas.js";
import { boxesOverlap, fillGroupBoxes, layoutGrid, layoutWindows, presetBoxes, sideBox } from "./layout.js";
import { defaultEdge, holeIdOf, isHole } from "./dockGrid.js";
import { useClient } from "./useClient.js";
import { collectBarWidgets, combineWindowTitleBar, resolveTitleBar } from "./titleBarActions.js";
import { getZoomFactor, resetUiZoom, stepUiZoom, themeWindow } from "./theme.js";
import { localeLoaded, localeRevision, localeWindow, panelTitle, useLocale } from "./locale.js";
import { resolveCaptureRect, resolveScreenshotTarget } from "./screenshot.js";

// Colors live in style.css as overrides of this theme's variables, so they follow a panel into its own window.
const theme = { ...themeAbyss, name: "lattice", dndOverlayBorder: "2px solid var(--accent)", dndTabIndicator: "line" };

const state = useClient();
const api = ref(null);
const dragging = ref(false);
const stage = ref(null);
const mainWindow = window;
const MinimumWindowWidth = 420;
const MinimumWindowHeight = 320;
let nextId = 1;
let composed = false;
let loadingViews = null;
let arranging = false;
let unloading = false;
let closingFromTree = false;
let appliedLayout = "";
let appliedEdits = 0;
const tabStyles = reactive({});
const activePanels = reactive({});
// The opened windows by name and how many empty places every window has, the main one too.
const popouts = reactive(new Map());
const popoutDocks = shallowReactive(new Map());
const popoutObservers = new Map();
const popoutLayouts = new WeakSet();
const gaps = reactive(new Map());
const savedPopouts = new Map();
const openingWindows = new Set();
const closingWindows = new Set();
const viewGroups = new Map();
const trackedWindows = new Map();
const appliedWindowRevisions = new WeakMap();
const MainWindow = "main";
const EmptyLayout = { windows: [{ name: MainWindow, root: { background: true, weight: 1 } }] };
let saveTimer = 0;
const SaveDelayMs = 400;
const ResizeWaitMs = 500;
const PopoutCloseWaitMs = 2000;
const HoleMinimum = 40;
const layoutSignature = computed(() => JSON.stringify(state.value.layout));

function defaultGroup(kind) {
  return panels[kind]?.group ?? "unassigned";
}

function groupName(id) {
  return id.startsWith("layout-group-") ? id.slice("layout-group-".length) : viewGroups.get(id);
}

function nameGroup(id, panel = api.value.getGroup(id)?.panels.find((item) => !isHole(item.id))) {
  const existing = groupName(id);
  if (existing) return existing;
  // Area links use the same persistent names that arrangeTree uses for group membership.
  const preferred = panel && (state.value.panels.find(({ name }) => name === panel.id)?.group ?? defaultGroup(panel.api.component));
  const taken = preferred && api.value.groups.some((other) => other.id !== id && groupName(other.id) === preferred);
  const name = preferred && !taken ? preferred : `group-${crypto.randomUUID()}`;
  viewGroups.set(id, name);
  return name;
}

function addPanelNode(panel, kind) {
  const group = nameGroup(panel.group.id, panel);
  const windowName = nameOfWindow(windowOfGroup(panel.group)) ?? MainWindow;
  client.request("addPanel", { name: panel.id, kind, group, window: windowName }).catch((failure) => {
    console.warn("panel was not created", failure.message);
    panel.api.close();
  });
}

const { t } = useLocale("wgui", "shell");
const { t: tControls } = useLocale("wgui", "controls");
const connection = computed(() => {
  if (state.value.errorCode === "NoAddress") return { online: false, text: t("connection.no_address") };
  if (state.value.error) return { online: false, text: state.value.error };
  if (!state.value.connected) return { online: false, text: t("connection.offline") };
  return { online: true, text: t("connection.online", { count: state.value.nodes.length }) };
});

// A panel is a node of the runtime tree; the view opens at once and leaves if the node is refused.
function open(component, position, target) {
  if (!position) {
    const dock = dockFor(target ?? window);
    const empty = dock?.freePlace();
    if (empty) return dock.openIn(empty, component);
  }
  if ((target ?? window) === window && !position) {
    const active = api.value.activeGroup;
    if (active && !isHole(active.panels[0]?.id ?? "")) position = { referenceGroup: active };
  }
  const name = `${component}-${nextId++}`;
  const place = target && groupIn(target);
  const panel = api.value.addPanel({
    id: name,
    title: panelTitle(panels[component]),
    component,
    minimumWidth: PanelMinimum.width,
    minimumHeight: PanelMinimum.height,
    ...(position ? { position } : place ? { position: { referenceGroup: place } } : {}),
  });
  addPanelNode(panel, component);
  return panel;
}

function panelOptions(name, kind, options) {
  return { id: name, title: panelTitle(panels[kind]) || kind, component: kind, minimumWidth: PanelMinimum.width, minimumHeight: PanelMinimum.height, ...options };
}

function createAreaPanel(kind, options) {
  const name = `${kind}-${nextId++}`;
  const panel = api.value.addPanel(panelOptions(name, kind, options));
  addPanelNode(panel, kind);
  return panel;
}

function reveal(kind, { open: shouldOpen = true, focus = false, target = mainWindow } = {}) {
  if (!api.value || !panels[kind]) return;
  const previousGroup = api.value.activeGroup;
  const matching = api.value.panels.filter((candidate) => !isHole(candidate.id) && candidate.api.component === kind);
  let panel = matching.find((candidate) => windowOfGroup(candidate.group) === target) ?? matching[0] ?? null;
  if (panel) {
    const owner = windowOfGroup(panel.group);
    if (owner !== target) owner?.focus();
    if (focus) {
      if (panel.group.activePanel !== panel) panel.api.setActive();
    } else if (panel.group.activePanel !== panel) {
      if (typeof panel.group.model?.openPanel === "function") panel.group.model.openPanel(panel, { skipSetGroupActive: true });
      else panel.api.setActive();
    }
  } else if (shouldOpen) {
    if (target !== mainWindow) {
      panel = open(kind, undefined, target);
    } else {
      const groupKey = defaultGroup(kind);
      const targetGroup = api.value.groups.find((group) => groupName(group.id) === groupKey);
      if (targetGroup) {
        panel = createAreaPanel(kind, { position: { referenceGroup: targetGroup } });
        viewGroups.set(panel.group.id, groupKey);
        scheduleSave();
      } else {
        panel = open(kind);
      }
    }
  }
  if (!panel) return;
  if (focus) {
    const group = panel.group;
    const view = windowOfGroup(group);
    const enter = () => {
      if (api.value?.activeGroup !== group) (group.activePanel ?? group).api.setActive();
      focusPanelElement(group.element?.querySelector?.(".wgui-panel"));
    };
    if (tabStyles[group.id]?.collapsed) void dockFor(view)?.toggle(group, false)?.then(() => nextTick(enter));
    else nextTick(enter);
  } else {
    const group = panel.group;
    const view = windowOfGroup(group);
    if (tabStyles[group.id]?.collapsed) void dockFor(view)?.toggle(group, false);
    if (previousGroup && previousGroup !== group && windowOfGroup(previousGroup) === view &&
        api.value.groups.includes(previousGroup) && api.value.activeGroup !== previousGroup) {
      (previousGroup.activePanel ?? previousGroup).api.setActive();
    }
  }
}

const areaOptions = {
  dock: () => api.value,
  nameOf: nameGroup,
  snapReach: () => state.value.snapPx,
  styles: () => tabStyles,
  restyle: styleTabs,
  requestFold,
  createPanel: createAreaPanel,
  onChange: scheduleSave,
};
const areaDock = createAreaDock({
  ...areaOptions,
  stage: () => stage.value,
  onGaps: (count) => (count ? gaps.set(MainWindow, count) : gaps.delete(MainWindow)),
});

const windowDefaultBar = computed(() => resolveTitleBar(state.value.windowBar, titleBarWidgets));

const titleBars = computed(() => new Map(state.value.windows.flatMap(({ name, titleBar }) => {
  const resolved = resolveTitleBar(titleBar, titleBarWidgets);
  return resolved ? [[name, resolved]] : [];
})));

const panelBars = computed(() => new Map(Object.entries(state.value.panelBars ?? {}).flatMap(([kind, titleBar]) => {
  const resolved = resolveTitleBar(titleBar, titleBarWidgets);
  return resolved ? [[kind, resolved]] : [];
})));

const groupBars = computed(() => new Map(state.value.groups.flatMap(({ name, titleBar }) => {
  const resolved = resolveTitleBar(titleBar, titleBarWidgets);
  return resolved ? [[name, resolved]] : [];
})));

const windowControlsItems = computed(() => windowDefaultBar.value
  ? [...windowDefaultBar.value.zones.left, ...windowDefaultBar.value.zones.center, ...windowDefaultBar.value.zones.right]
  : []);

function syncGroupActivePanel(group) {
  if (!group) return;
  const panel = group.activePanel;
  if (!panel || isHole(panel.id)) {
    if (group.id in activePanels) delete activePanels[group.id];
    return;
  }
  const current = activePanels[group.id];
  if (current && current.id === panel.id && current.component === panel.api.component) return;
  activePanels[group.id] = { id: panel.id, component: panel.api.component };
}

function syncAllActivePanels() {
  const ready = api.value;
  if (!ready) return;
  const alive = new Set(ready.groups.map((group) => group.id));
  for (const id of Object.keys(activePanels)) if (!alive.has(id)) delete activePanels[id];
  for (const group of ready.groups) syncGroupActivePanel(group);
}

function groupZoneItems(group, zone) {
  if (tabStyles[group.id]?.collapsed) return [];
  const active = activePanels[group.id];
  const name = groupName(group.id);
  return [
    ...(active ? panelBars.value.get(active.component)?.zones[zone] ?? [] : []),
    ...(name ? groupBars.value.get(name)?.zones[zone] ?? [] : []),
  ];
}

function windowControlsContext(target) {
  return {
    windowName: nameOfWindow(target) ?? MainWindow,
    ready: Boolean(api.value) && panelsLoaded.value && state.value.connected,
    connection: connection.value,
  };
}

function groupHeaderContext(group) {
  const active = activePanels[group.id];
  const target = windowOfGroup(group);
  return {
    windowName: nameOfWindow(target) ?? MainWindow,
    groupName: groupName(group.id) ?? "",
    panelName: active?.id ?? "",
    panelKind: active?.component ?? "",
    selected: state.value.selected,
    selectedPath: state.value.selectedPath ?? "",
    ready: Boolean(api.value) && panelsLoaded.value && state.value.connected,
    connection: connection.value,
  };
}

function windowChrome(name, target, dock) {
  const ownBar = titleBars.value.get(name);
  const useDefaultBar = Boolean(target.wguiWindow) && state.value.connected && Boolean(windowDefaultBar.value);
  if (ownBar) {
    return {
      titleBar: combineWindowTitleBar(ownBar, windowDefaultBar.value, useDefaultBar),
      fallbackControls: Boolean(target.wguiWindow) && !useDefaultBar && !ownBar.zones.right.length,
      className: "",
    };
  }
  if (!target.wguiWindow) return { className: "window-without-header" };
  const area = dock?.areas.value.reduce((right, candidate) =>
    candidate.y === 0 && (!right || candidate.x > right.x) ? candidate : right, null);
  const tabs = tabStyles[area?.group];
  // The top-right tab strip keeps the window controls when a split creates another group.
  if (area?.group && area.w >= PanelMinimum.width && !area.collapsed && (tabs?.edge ?? "top") === "top" && tabs?.tabs !== "none")
    return { tabGroup: area.group, className: "window-without-header" };
  return {
    titleBar: useDefaultBar ? windowDefaultBar.value : null,
    fallbackControls: !useDefaultBar,
    className: "window-with-compact-header",
  };
}

const mainChrome = computed(() => windowChrome(MainWindow, window, areaDock));
const popoutChrome = computed(() => new Map([...popouts].map(([name, target]) =>
  [name, windowChrome(name, target, popoutDocks.get(name))])));
const tabWindowControls = computed(() => {
  const controls = new Map();
  const items = state.value.connected ? windowControlsItems.value : [];
  const attach = (chrome, target) => {
    if (chrome.tabGroup) controls.set(chrome.tabGroup, { target, items, context: windowControlsContext(target) });
  };
  attach(mainChrome.value, window);
  for (const [name, chrome] of popoutChrome.value) {
    attach(chrome, popouts.get(name));
  }
  return controls;
});

function dockFor(target) {
  return target === window ? areaDock : popoutDocks.get(nameOfWindow(target));
}

const popoutPlaced = new WeakMap();

function placePopoutGroup(area) {
  const group = api.value.getGroup(area.group);
  if (!group) return;
  if (!popoutLayouts.has(group)) {
    popoutLayouts.add(group);
    const layout = group.layout.bind(group);
    group.layout = (width, height) => {
      const target = windowOfGroup(group);
      const bounds = target !== window && dockFor(target)?.visibleAreas.value.find((entry) => entry.group === group.id);
      layout(bounds?.w ?? width, bounds?.h ?? height);
    };
  }
  const { element } = group;
  const prev = popoutPlaced.get(group);
  if (prev && prev.x === area.x && prev.y === area.y && prev.w === area.w && prev.h === area.h && element.classList.contains("wgui-area-group")) {
    return;
  }
  element.classList.add("wgui-area-group");
  if (!prev || prev.x !== area.x) element.style.setProperty("--area-x", `${area.x}px`);
  if (!prev || prev.y !== area.y) element.style.setProperty("--area-y", `${area.y}px`);
  if (!prev || prev.w !== area.w) element.style.setProperty("--area-w", `${area.w}px`);
  if (!prev || prev.h !== area.h) element.style.setProperty("--area-h", `${area.h}px`);
  const resized = !prev || prev.w !== area.w || prev.h !== area.h;
  popoutPlaced.set(group, { x: area.x, y: area.y, w: area.w, h: area.h });
  if (resized) group.layout(area.w, area.h);
}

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
  if (location.type === "floating") return window;
  return location.type === "popout" ? location.getWindow() : location.type === "grid" ? window : null;
}

function nameOfWindow(target) {
  return target === window ? MainWindow : [...popouts].find(([, opened]) => opened === target)?.[0];
}

function dressHole(group) {
  group.api.setConstraints({ minimumWidth: HoleMinimum, minimumHeight: HoleMinimum });
  group.element.classList.add("background-hole");
  group.header.hidden = true;
  group.locked = true;
}

function requestedWindow(name) {
  return state.value.windows.find((entry) => entry.name === name && entry.openWhenEmpty);
}

function isEmptyRequestedWindow(name) {
  return requestedWindow(name) && popoutDocks.get(name)?.areas.value.every(({ group }) => group === null);
}

function pickWindowPanel(event, target) {
  const anchor = event.currentTarget;
  const { left, bottom } = anchor.getBoundingClientRect();
  const items = Object.values(panels).map((panel) => ({
    label: panelTitle(panel), action: () => open(panel.kind, undefined, target),
  }));
  openContextMenu({ x: left, y: bottom, target: anchor }, items, { anchor, label: t("window.open_panel") });
}

async function removeRequestedWindow(name) {
  closingWindows.add(name);
  try {
    await client.request("removeWindow", { name });
  } catch (failure) {
    closingWindows.delete(name);
    console.warn("window was not removed", failure.message);
  }
}

async function openRequestedWindow(saved) {
  const { name } = saved;
  openingWindows.add(name);
  const id = holeIdOf(name);
  try {
    const { width, height } = dimensions(name, saved);
    const { x = window.screenX + 32, y = window.screenY + 48 } = nativeWindowGeometry(saved);
    const position = { left: x, top: y, width, height };
    const hole = api.value.addPanel({ id, component: "hole", title: "", inactive: true, floating: { position } });
    dressHole(hole.group);
    if (await api.value.addPopoutGroup(hole, { popoutUrl, position })) return;
    throw new Error("Dockview could not open the window");
  } catch (failure) {
    api.value?.getPanel(id)?.api.close();
    if (!arranging && !unloading) {
      console.warn("window could not be opened", failure.message);
      await removeRequestedWindow(name);
    }
  } finally {
    openingWindows.delete(name);
  }
}

function openRequestedWindows() {
  const { windows, connected } = state.value;
  for (const name of closingWindows) {
    if (!windows.some((entry) => entry.name === name)) closingWindows.delete(name);
  }
  if (arranging || !composed || !connected || !stage.value) return;
  for (const saved of windows) {
    if (saved.openWhenEmpty && !popouts.has(saved.name) && !openingWindows.has(saved.name) && !closingWindows.has(saved.name))
      void openRequestedWindow(saved);
  }
}

function clearGaps() {
  gaps.clear();
}

async function openInitialPanels() {
  const opened = [];
  for (const { kind, underlay } of Object.values(panels)) {
    if (underlay) continue;
    const panel = { name: `${kind}-${nextId++}`, kind, group: defaultGroup(kind) };
    await client.request("addPanel", { ...panel, window: MainWindow });
    opened.push(panel);
  }
  return opened;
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

function nativeWindowGeometry({ position, placed = true, size, state } = {}) {
  const [x, y] = position ?? [];
  const [width, height] = size ?? [];
  return {
    ...(placed && Number.isFinite(x) && Number.isFinite(y) ? { x, y } : {}),
    ...(width > 0 && height > 0 ? { width, height } : {}),
    ...(state ? { state } : {}),
  };
}

function arrangeTree(placements, active, geometry = new Map(), layoutChanges, foldMetrics) {
  const windows = [...placements].map(([name, groups]) => ({
    name, groups: [...groups].map(([name, panels]) => ({
      name, panels, active: active.get(name) ?? panels[0] ?? "", geometry: geometry.get(name),
    })),
  }));
  return client.request("arrangeTree", { windows, layoutEdits: appliedEdits, layoutRevision: state.value.layout?.revision ?? 0, layoutChanges, foldMetrics });
}

async function requestFold(op, fields) {
  try {
    return await client.request(op, { ...fields, layoutEdits: appliedEdits, layoutRevision: state.value.layout?.revision ?? 0 });
  } catch (failure) {
    console.warn("workspace group could not be folded", failure.message);
    return false;
  }
}

function dimensions(name, saved) {
  const { clientWidth: width, clientHeight: height } = stage.value;
  if (name === MainWindow) return { width, height };
  const [savedWidth, savedHeight] = saved?.size ?? [];
  return {
    width: savedWidth > 0 ? savedWidth : Math.max(MinimumWindowWidth, Math.round(width * 0.65)),
    height: savedHeight > 0 ? savedHeight : Math.max(MinimumWindowHeight, Math.round(height * 0.75)),
  };
}

function renderWindows(windows, live, active) {
  const { width, height } = dimensions(MainWindow);
  const previous = api.value.toJSON();
  const main = windows.find(({ name }) => name === MainWindow);
  const rectangles = main.rectangles ?? presetBoxes(main, width, height);
  const names = [];
  const styles = new Map();
  const groupState = ({ id, views, tabs = "standard", edge = defaultEdge(tabs), collapsed }) => {
    names.push(...views);
    styles.set(id, { tabs, edge, collapsed });
    return { id, views, activeView: views.find((name) => active.has(name)) ?? views[0] };
  };
  const floatingGroups = rectangles.map(({ x, y, w, h, ...area }) => ({
    data: groupState(area), position: { left: x, top: y, width: w, height: h },
  }));

  clearGaps();
  savedPopouts.clear();
  const popoutGroups = windows.filter(({ name }) => name !== MainWindow).map((windowLayout) => {
    const { name, monitor } = windowLayout;
    const saved = state.value.windows.find((entry) => entry.name === name);
    const { x = window.screenX + 32, y = window.screenY + 48 } = nativeWindowGeometry(saved);
    const { width, height } = dimensions(name, saved);
    const before = names.length;
    const rectangles = windowLayout.rectangles ?? presetBoxes(windowLayout, width, height);
    // The Dockview grid holds the tab groups. Their visible rectangles belong to the area compositor.
    const groups = rectangles.map((box) => ({ ...box, weight: 1 }));
    if (saved?.openWhenEmpty) {
      const hole = holeIdOf(name);
      groups.push({ id: hole, views: [hole], weight: 1 });
    }
    const grid = layoutGrid({ axis: "columns", children: groups }, width, height, groupState);
    const plan = { name, monitor, state: saved?.state, rectangles, width, height,
      inferLinks: windowLayout.inferLinks ?? !windowLayout.rects };
    for (const view of names.slice(before)) savedPopouts.set(view, plan);
    return {
      grid, url: popoutUrl, gridReferenceGroup: saved?.reference || undefined,
      position: { left: x, top: y, width, height },
    };
  });
  const serialized = panelStates(names);
  for (const { name, kind } of live) {
    if (serialized[name]) serialized[name] = previous.panels[name] ?? { ...serialized[name], contentComponent: kind, title: panels[kind].title };
  }
  const grid = { root: { type: "branch", data: [], size: height }, width, height, orientation: "HORIZONTAL" };
  api.value.fromJSON({ grid, panels: serialized, floatingGroups, popoutGroups, activeGroup: previous.activeGroup }, { reuseExistingPanels: true });
  for (const id of Object.keys(tabStyles)) delete tabStyles[id];
  for (const group of api.value.groups) {
    const style = styles.get(group.id);
    if (!style) continue;
    styleTabs(group, style.tabs, style.edge);
  }
  for (const hole of api.value.panels.filter((panel) => isHole(panel.id))) dressHole(hole.group);
  areaDock.adopt(rectangles, main.inferLinks ?? !main.rects);
  if (main.monitor) window.wguiWindow?.restore({ monitor: main.monitor });
  syncAllActivePanels();

  const numbers = live.map(({ name }) => Number(name.split("-").at(-1))).filter(Number.isFinite);
  nextId = Math.max(nextId - 1, ...numbers) + 1;
}

async function applyLayout(opened = []) {
  const live = new Map(state.value.panels.map(({ name, kind, group }) => [name, { name, kind, group: group ?? defaultGroup(kind) }]));
  for (const panel of opened) live.set(panel.name, panel);
  for (const panel of api.value.panels) if (!isHole(panel.id) && !live.has(panel.id)) {
    const kind = panel.api.component;
    live.set(panel.id, { name: panel.id, kind, group: groupName(panel.group.id) ?? defaultGroup(kind) });
  }
  const available = [...live.values()].filter(({ kind }) => panels[kind]);
  const placements = new Map();
  const styles = new Map();
  const visibleWindows = layoutWindows(state.value.layout ?? EmptyLayout, available, placements, styles);
  for (const { name, group, kind } of live.values()) if (!panels[kind]) {
    const owner = [...placements.values()].find((groups) => groups.has(group)) ?? placements.get(MainWindow);
    owner.set(group, [...(owner.get(group) ?? []), name]);
  }
  const active = new Set([...api.value.groups.map(({ activePanel }) => activePanel?.id), ...state.value.groups.map(({ active }) => active)]);
  const activeByGroup = new Map();
  const emptyGeometry = new Map();
  const fixed = new Map((state.value.layout?.windows ?? []).flatMap((window) => (window.rects ?? []).map((record) => [record.group, record])));
  for (const [, groups] of placements) for (const [name, views] of groups) {
    const remembered = views.find((view) => active.has(view));
    if (remembered) activeByGroup.set(name, remembered);
    const { tabs = "standard", edge = defaultEdge(tabs), collapsed } = styles.get(name) ?? {};
    const { left = 0, top = 0, right = 0, bottom = 0, links = {} } = fixed.get(name) ?? {};
    emptyGeometry.set(name, { left, top, right, bottom, links, tabs, edge, collapsed: collapsed ?? {} });
  }
  await arrangeTree(placements, activeByGroup, emptyGeometry);
  renderWindows(visibleWindows, available, active);
}

function restoreGroups({ windows, panels: savedPanels, groups } = state.value) {
  const live = savedPanels.filter(({ kind }) => panels[kind]);
  const suggested = layoutWindows(state.value.layout ?? EmptyLayout, live);
  const members = new Map();
  for (const { name, kind, group = defaultGroup(kind) } of live) {
    if (!members.has(group)) members.set(group, []);
    members.get(group).push(name);
  }
  const restored = [];
  for (const saved of windows) {
    const { name } = saved;
    const preset = suggested.find((window) => window.name === name);
    const { width, height } = dimensions(name, saved);
    const occupied = groups.filter((group) => name === group.window && members.has(group.name)).map((group) => ({
      ...group, id: `layout-group-${group.name}`, views: members.get(group.name),
    }));
    if (name !== MainWindow && !occupied.length) continue;
    const suggestions = presetBoxes(preset, width, height);
    const rectangles = fillGroupBoxes(occupied, suggestions, width, height);
    restored.push({ name, ...(name !== MainWindow ? { monitor: preset?.monitor } : {}), rectangles, inferLinks: false });
  }
  if (!restored.some(({ name }) => name === MainWindow)) restored.push({ name: MainWindow, rectangles: [], inferLinks: false });
  renderWindows(restored, live, new Set(groups.map(({ active }) => active)));
}

// Let Dockview redock the contents of each window before rebuilding its groups.
function closeLayoutPopouts() {
  const dock = api.value;
  return Promise.all(dock.getPopouts().map(({ id, window: opened }) => new Promise((resolve, reject) => {
    const stop = dock.onDidRemovePopoutGroup(({ id: closed }) => {
      if (closed !== id) return;
      clearTimeout(timeout);
      stop.dispose();
      resolve();
    });
    const timeout = setTimeout(() => {
      stop.dispose();
      reject(new Error(`Window ${id} did not close`));
    }, PopoutCloseWaitMs);
    if (opened.wguiWindow) opened.wguiWindow.close();
    else opened.close();
  })));
}

async function applySelectedLayout() {
  if (arranging || movingDivider() || !api.value || appliedLayout === layoutSignature.value) return;
  clearTimeout(saveTimer);
  arranging = true;
  appliedLayout = layoutSignature.value;
  try {
    await closeLayoutPopouts();
    appliedLayout = layoutSignature.value;
    appliedEdits = state.value.layoutEdits;
    await applyLayout();
    finishArranging(true);
  } catch (failure) {
    console.warn("layout was not applied", failure);
    finishArranging();
  }
}

async function arrange() {
  arranging = true;
  const main = state.value.windows.find((window) => window.name === MainWindow);
  const { width: savedWidth } = nativeWindowGeometry(main);
  appliedLayout = layoutSignature.value;
  appliedEdits = state.value.layoutEdits;
  try {
    if (state.value.groups.some(({ left, top, right, bottom }) => right > left && bottom > top)) restoreGroups();
    else {
      // A title bar can declare the main window before its first native bounds are saved.
      const opened = !savedWidth && !state.value.panels.length ? await openInitialPanels() : [];
      await applyLayout(opened);
    }
  } catch (failure) {
    console.warn("saved layout was not restored", failure);
    api.value.clear();
    for (const id of Object.keys(tabStyles)) delete tabStyles[id];
    areaDock.adopt([]);
  }
  finishArranging(true);
}

async function applyTreeEdits() {
  if (!composed || arranging || !api.value ||
      appliedLayout !== layoutSignature.value || appliedEdits === state.value.layoutEdits) return;
  if (movingDivider()) return;
  clearTimeout(saveTimer);
  const structureChanged = state.value.layoutStructureEdit > appliedEdits;
  if (!structureChanged || panelGroupsAreOpen()) {
    appliedEdits = state.value.layoutEdits;
    if (structureChanged) {
      closeRemovedPanels();
      showUnplacedPanels();
      for (const { active } of state.value.groups) {
        const panel = api.value.getPanel(active);
        if (panel && panel.group.activePanel !== panel) panel.api.setActive();
      }
    }
    updateAreas();
    saveTimer = setTimeout(() => saveLayout(false), SaveDelayMs);
    return;
  }
  arranging = true;
  try {
    await closeLayoutPopouts();
    appliedEdits = state.value.layoutEdits;
    restoreGroups();
    finishArranging(true);
  } catch (failure) {
    console.warn("workspace edit was not displayed", failure);
    finishArranging();
  }
}

function panelGroupsAreOpen() {
  const { groups, panels: saved } = state.value;
  const destinations = new Map(groups.map(({ name, window }) => [name, window]));
  const visible = new Map(api.value.groups.map((group) => [groupName(group.id), nameOfWindow(windowOfGroup(group))]));
  const desired = new Map(saved.filter(({ kind }) => panels[kind]).map(({ name, group }) => [name, group]));
  return [...desired.values()].every((group) => visible.has(group) && visible.get(group) === destinations.get(group)) &&
    api.value.panels.every((panel) => isHole(panel.id) || !desired.has(panel.id) || desired.get(panel.id) === groupName(panel.group.id));
}

function closeRemovedPanels() {
  const saved = new Set(state.value.panels.map(({ name }) => name));
  closingFromTree = true;
  try {
    for (const panel of [...api.value.panels]) if (!isHole(panel.id) && !saved.has(panel.id)) panel.api.close();
  } finally {
    closingFromTree = false;
  }
}

function updateAreas() {
  const groups = new Map(state.value.groups.map((group) => [group.name, group]));
  for (const [name, dock] of [[MainWindow, areaDock], ...popoutDocks]) {
    const element = name === MainWindow ? stage.value : popouts.get(name)?.document.querySelector(".dv-popout-window");
    if (!element?.clientWidth || !element.clientHeight) continue;
    const rectangles = [];
    for (const area of dock.areas.value) {
      if (area.group === null) continue;
      const group = groups.get(groupName(area.group));
      const box = group && group.window === name && sideBox(group, element.clientWidth, element.clientHeight);
      if (box && !rectangles.some((other) => boxesOverlap(box, other))) rectangles.push({ ...group, ...box, id: area.group });
    }
    if (rectangles.length === dock.areas.value.filter((area) => area.group !== null).length)
      dock.adopt(rectangles, false, true);
  }
}

// Dockview reports changes and opens secondary windows asynchronously.
function finishArranging(save = false) {
  api.value.popoutRestorationPromise.finally(() => setTimeout(() => {
    const current = appliedLayout === layoutSignature.value && appliedEdits === state.value.layoutEdits;
    if (save && current) showUnplacedPanels();
    arranging = false;
    if (save && current) saveLayout();
    if (appliedLayout !== layoutSignature.value) applySelectedLayout();
    else applyTreeEdits();
    openRequestedWindows();
  }, SaveDelayMs));
}

function showUnplacedPanels() {
  for (const { name, kind, group } of state.value.panels) {
    if (!panels[kind] || api.value.getPanel(name)) continue;
    const key = group ?? defaultGroup(kind);
    const existing = api.value.groups.find((view) => groupName(view.id) === key);
    const view = api.value.addPanel(panelOptions(name, kind, { position: existing ? { referenceGroup: existing } : { direction: "right" } }));
    viewGroups.set(view.group.id, key);
    const number = Number(name.split("-").at(-1));
    if (Number.isFinite(number)) nextId = Math.max(nextId, number + 1);
  }
  areaDock.adoptStrays();
}

// Wait for the restored native dimensions before building the workspace.
function restoreMainWindow(saved) {
  const geometry = nativeWindowGeometry(saved);
  window.wguiWindow?.restore(geometry);
  const resized = geometry.width && (geometry.width !== window.innerWidth || geometry.height !== window.innerHeight);
  if (!window.wguiWindow || !(resized || (geometry.state && geometry.state !== "normal"))) return Promise.resolve();
  return new Promise((resolve) => {
    window.addEventListener("resize", resolve, { once: true });
    setTimeout(resolve, ResizeWaitMs);
  });
}

function trackWindow(name, target) {
  if (!target.wguiWindow) return;
  trackedWindows.set(name, target);
  target.wguiWindow.onState(({ revision, x, y, width, height, state }) => {
    if (trackedWindows.get(name) !== target) return;
    const geometry = { size: [width, height], state };
    if (Number.isFinite(x) && Number.isFinite(y)) geometry.position = [x, y];
    const viewport = target === window ? stage.value : target.document.querySelector(".dv-popout-window");
    const groupMinimum = viewport?.clientWidth && viewport.clientHeight
      ? [PanelMinimum.width / viewport.clientWidth, PanelMinimum.height / viewport.clientHeight] : undefined;
    client.request("windowState", { name, revision, state: geometry, groupMinimum }).catch(() => {});
  });
  applyWindowRequests(state.value.windows);
}

function applyWindowRequests(windows) {
  for (const { name, geometryRequest } of windows) {
    const target = trackedWindows.get(name);
    if (!target || !geometryRequest || appliedWindowRevisions.get(target) === geometryRequest.revision) continue;
    target.wguiWindow.restore({ ...nativeWindowGeometry(geometryRequest.values), revision: geometryRequest.revision });
    appliedWindowRevisions.set(target, geometryRequest.revision);
  }
}

watch(() => state.value.windows, (windows) => {
  applyWindowRequests(windows);
  openRequestedWindows();
});

function setWindow(name, windowState) {
  client.request("setWindow", { name, state: windowState }).catch((failure) => console.warn("window was not saved", failure.message));
}

function nameOfPopout(entry) {
  const target = windowOfGroup(api.value.getGroup(firstGroupId(entry)));
  return [...popouts].find(([, opened]) => opened === target)?.[0];
}

function dockMembership() {
  const placements = new Map([[MainWindow, new Map()]]);
  if (state.value.layout) layoutWindows(state.value.layout, [], placements);
  const active = new Map();
  const rendered = api.value.groups.filter((group) => group.panels.some((panel) => !isHole(panel.id)));
  const placed = new Set();
  for (const view of rendered) {
    const tabs = view.panels.filter(({ id }) => !isHole(id));
    const group = nameGroup(view.id, tabs[0]);
    for (const groups of placements.values()) groups.delete(group);
    const name = nameOfWindow(windowOfGroup(view)) ?? MainWindow;
    if (!placements.has(name)) placements.set(name, new Map());
    const views = tabs.map(({ id }) => id);
    placements.get(name).set(group, views);
    active.set(group, view.activePanel?.id);
    views.forEach((id) => placed.add(id));
  }
  for (const panel of state.value.panels) if (!placed.has(panel.name) && !panels[panel.kind]) {
    const group = panel.group ?? defaultGroup(panel.kind);
    const window = [...placements.values()].find((groups) => groups.has(group)) ?? placements.get(MainWindow);
    window.set(group, [...(window.get(group) ?? []), panel.name]);
  }
  return { placements, active };
}

function countLayoutChanges(placements, geometry) {
  const { layout, windows } = state.value;
  if (!layout) return 0;
  const expected = new Map();
  const open = [...geometry.keys()].map((group) => ({ name: group, group }));
  for (const preset of layoutWindows(layout, open)) {
    const { name } = preset;
    const { width, height } = dimensions(name, windows.find((window) => window.name === name));
    if (!width || !height) continue;
    const boxes = presetBoxes(preset, width, height).map((box) => ({ ...box, group: box.id, name: groupName(box.id) }));
    const linked = preset.rects ? updateAreaLinks(boxes, boxes, false) : inferAreaLinks(boxes, { width, height });
    for (const box of linked) {
      const { tabs = "standard", edge = defaultEdge(tabs), collapsed, links } = box;
      expected.set(box.name, { name, ...areaSides(box), scale: { left: width, right: width, top: height, bottom: height }, tabs, edge, collapsed, links });
    }
  }
  const equalFold = (a = {}, b = {}) => a.axis === b.axis && a.letter === b.letter && a.size === b.size &&
    a.trailing === b.trailing && a.before?.tabs === b.before?.tabs && a.before?.edge === b.before?.edge;
  let count = 0;
  for (const [window, groups] of placements) for (const group of groups.keys()) {
    const current = geometry.get(group);
    if (!current) continue;
    const target = expected.get(group);
    if (!target || target.name !== window || target.tabs !== current.tabs || target.edge !== current.edge ||
      !equalFold(target.collapsed, current.collapsed) || Object.keys(target.scale).some((side) =>
        Math.abs(current[side] * target.scale[side] - target[side]) > 2 || current.links?.[side] !== target.links?.[side])) ++count;
  }
  return count;
}

function movingDivider() {
  return Boolean(areaDock.held.value || [...popoutDocks.values()].some((dock) => dock.held.value));
}

async function saveLayout(writeBounds = true) {
  if (movingDivider() || appliedEdits !== state.value.layoutEdits) return;
  const signature = layoutSignature.value;
  const geometry = new Map();
  const remember = ({ id, collapsed, ...bounds }) => {
    const name = groupName(id);
    if (!name) return;
    const { tabs = "standard", edge = defaultEdge(tabs) } = tabStyles[id] ?? {};
    geometry.set(name, { ...bounds, tabs, edge, collapsed: collapsed ?? {} });
  };
  try {
    const membership = dockMembership();
    for (const dock of popoutDocks.values()) dock.adoptStrays();
    for (const dock of [areaDock, ...popoutDocks.values()]) for (const area of dock.geometry()) remember(area);
    const popoutGroups = api.value.toJSON().popoutGroups ?? [];
    const foldMetrics = [[MainWindow, areaDock], ...popoutDocks].map(([name, dock]) => dock.foldMetrics(name));
    await arrangeTree(membership.placements, membership.active, writeBounds ? geometry : new Map(),
      countLayoutChanges(membership.placements, geometry), foldMetrics);
    if (arranging || signature !== layoutSignature.value || appliedEdits !== state.value.layoutEdits) return;
    for (const entry of popoutGroups) {
      const name = nameOfPopout(entry);
      if (name) setWindow(name, { reference: entry.gridReferenceGroup ?? "" });
    }
  } catch (failure) {
    if (failure.code !== "StaleLayout") console.warn("workspace layout was not saved", failure.message);
  }
}

function scheduleSave({ immediate = false } = {}) {
  if (arranging || movingDivider()) return;
  if (appliedLayout !== layoutSignature.value) {
    void applySelectedLayout();
    return;
  }
  if (appliedEdits !== state.value.layoutEdits) {
    void applyTreeEdits();
    return;
  }
  clearTimeout(saveTimer);
  if (immediate) void saveLayout();
  else saveTimer = setTimeout(saveLayout, SaveDelayMs);
}

watch(() => state.value.layoutEdits, applyTreeEdits);

watch(layoutSignature, () => {
  if (appliedLayout) applySelectedLayout();
});

// Panels, floating views, and title bar widgets use the same package modules.
const viewSignature = computed(() => {
  const { panelViews, floatingViews: overlays = [], windows, panelBars: bars = {}, groups = [], windowBar } = state.value;
  if (!panelViews) return null;
  const widgets = [
    ...windows.flatMap(({ titleBar }) => collectBarWidgets(titleBar)),
    ...Object.values(bars).flatMap((bar) => collectBarWidgets(bar)),
    ...groups.flatMap(({ titleBar }) => collectBarWidgets(titleBar)),
    ...collectBarWidgets(windowBar),
  ];
  return JSON.stringify([panelViews, widgets, overlays]);
});
watch(viewSignature, (signature) => {
  if (!signature) return;
  loadingViews = (loadingViews ?? Promise.resolve())
    .catch((failure) => console.warn("Workspace views were not loaded", failure))
    .then(() => loadViews(...JSON.parse(signature)));
}, { immediate: true });

watch(
  [api, () => state.value.connected, panelsLoaded, localeLoaded],
  ([ready, connected, loaded, localized]) => {
    if (!ready || !connected || !loaded || !localized || composed) return;
    composed = true;
    // The zones along the window border would take a tab that its own strip does not accept.
    ready.onWillShowOverlay((event) => {
      if (event.kind === "edge" && overTabStrip(event.nativeEvent)) event.preventDefault();
      markTabStripEnd(event);
    });
    ready.onWillClosePopoutWindow(({ window: closing }) => {
      if (activeContextMenu.value?.view === closing) closeContextMenu();
      const name = [...popouts].find(([, opened]) => opened === closing)?.[0];
      if (!name) return;
      if (!arranging && !unloading) {
        // Dockview returns whatever remains in the closing document. Close its tabs through the usual panel path.
        const tabs = ready.panels.filter((panel) => panel.group.element.ownerDocument.defaultView === closing);
        for (const panel of tabs) panel.api.close();
        gaps.delete(name);
        if (requestedWindow(name)) void removeRequestedWindow(name);
      }
      popouts.delete(name);
      popoutDocks.delete(name);
      popoutObservers.get(name)?.disconnect();
      popoutObservers.delete(name);
      if (trackedWindows.get(name) === closing) trackedWindows.delete(name);
      if (!arranging && !unloading) setTimeout(() => areaDock.adoptStrays());
    });
    ready.onDidAddPopoutGroup(({ group, window: opened }) => {
      // The name outlives the run, unlike the group id: it is what the saved position is found by.
      areaDock.poppedOut(group);
      const saved = savedPopouts.get(group.panels[0]?.id);
      if (saved) {
        for (const [panel, plan] of savedPopouts) if (plan === saved) savedPopouts.delete(panel);
      }
      const requested = state.value.windows.find(({ name, openWhenEmpty }) => openWhenEmpty && holeIdOf(name) === group.panels[0]?.id);
      const name = saved?.name ?? requested?.name ?? `popout-${crypto.randomUUID().slice(0, 8)}`;
      const hole = isHole(group.panels[0]?.id ?? "");
      if (hole) dressHole(group);
      popouts.set(name, opened);
      themeWindow(opened);
      localeWindow(opened);
      opened.document.body.classList.add("area-popout");
      const element = opened.document.querySelector(".dv-popout-window");
      if (element) {
        const dock = createAreaDock({ ...areaOptions, stage: () => element,
          acceptsGroup: (candidate) => windowOfGroup(candidate) === opened,
          placeGroup: placePopoutGroup,
          createGroup: () => ready.addGroup({ referenceGroup: groupIn(opened) ?? ready.getPanel(holeIdOf(name))?.group, direction: "right" }),
          onGaps: (count) => (count ? gaps.set(name, count) : gaps.delete(name)),
        });
        popoutDocks.set(name, dock);
        const size = { width: element.clientWidth, height: element.clientHeight };
        const rectangles = saved ? scaleAreas(saved.rectangles, saved, size) :
          hole ? [] : [{ id: group.id, x: 0, y: 0, w: size.width, h: size.height }];
        dock.adopt(rectangles, saved?.inferLinks);
        const observer = new opened.ResizeObserver(dock.resized);
        observer.observe(element);
        popoutObservers.set(name, observer);
      }
      opened.wguiWindow?.setName(name);
      if (saved) opened.wguiWindow?.restore({ state: saved.state, monitor: saved.monitor });
      else if (requested) opened.wguiWindow?.restore({ ...nativeWindowGeometry(requested), ...dimensions(name, requested) });
      watchDrags(opened.document);
      watchInput(opened);
      watchWebKeybinds(opened, (verb) => handleNavVerb(verb, opened));
      watchWindowFocus(opened);
      watchContextMenu(opened, tControls, () => contextMenuOptions(opened));
      opened.addEventListener("keydown", (event) => { const dock = dockFor(opened); if (dock) dock.tearing.value = event.ctrlKey; }, true);
      opened.addEventListener("keyup", (event) => { const dock = dockFor(opened); if (dock) dock.tearing.value = event.ctrlKey; }, true);
      trackWindow(name, opened);
    });
    restoreMainWindow(state.value.windows.find((candidate) => candidate.name === MainWindow)).then(async () => {
      await arrange();
      syncAllActivePanels();
      ready.onDidLayoutChange(() => {
        if (!movingDivider()) syncAllActivePanels();
        scheduleSave();
      });
      ready.onDidAddPanel((panel) => {
        if (panel?.group) syncGroupActivePanel(panel.group);
      });
      ready.onDidMovePanel(() => {
        syncAllActivePanels();
        scheduleSave();
      });
      ready.onDidActivePanelChange((panel) => {
        if (panel?.group) syncGroupActivePanel(panel.group);
        scheduleSave();
      });
      ready.onWillDrop((event) => {
        if (event.group) dockFor(windowOfGroup(event.group))?.willDrop(event);
      });
      ready.onDidRemoveGroup((group) => {
        delete activePanels[group.id];
        areaDock.groupRemoved(group);
        for (const dock of popoutDocks.values()) dock.groupRemoved(group);
      });
      stageObserver = new ResizeObserver(() => areaDock.resized());
      stageObserver.observe(stage.value);
      ready.onDidRemovePanel((panel) => {
        delete panelTitles[panel.id];
        delete panelStatuses[panel.id];
        syncAllActivePanels();
        if (!arranging && !closingFromTree && !isHole(panel.id)) client.request("removePanel", { name: panel.id }).catch(() => {});
      });
      trackWindow(MainWindow, window);
      watchEffect(() => {
        for (const [name, opened] of popouts) {
          opened.document.body.classList.toggle("layered", gaps.has(name));
          opened.document.body.classList.toggle("dragging", dragging.value);
          const mode = popoutChrome.value.get(name)?.className;
          opened.document.body.classList.toggle("window-without-header", mode === "window-without-header");
          opened.document.body.classList.toggle("window-with-compact-header", mode === "window-with-compact-header");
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

function canDetach(panel) {
  const target = windowOfGroup(panel.group);
  return target === window || api.value.panels.some((other) =>
    other.id !== panel.id && !isHole(other.id) && windowOfGroup(other.group) === target);
}

// Detach a tab relative to its source window, keeping its panel instance in Dockview.
function popOut(panel) {
  if (!canDetach(panel)) return;
  const { element } = panel.group;
  const bounds = element.getBoundingClientRect();
  const target = element.ownerDocument.defaultView;
  const zoom = getZoomFactor();
  const position = {
    left: target.screenX + Math.round(bounds.left * zoom),
    top: target.screenY + Math.round(bounds.top * zoom),
    width: Math.max(Math.round(bounds.width * zoom), MinimumWindowWidth),
    height: Math.max(Math.round(bounds.height * zoom), MinimumWindowHeight),
  };
  api.value.addPopoutGroup(panel, { popoutUrl, position });
}

watch([api, localeRevision], ([ready]) => {
  if (!ready) return;
  for (const panel of ready.panels) {
    if (isHole(panel.id)) continue;
    const descriptor = panels[panel.api.component];
    if (descriptor) panel.api.setTitle(panelTitle(descriptor));
  }
});

function resolveTabContext(tabApi) {
  const group = tabApi?.group;
  if (!group) return null;
  const panel = api.value?.getPanel(tabApi.id) ?? null;
  const current = tabStyles[group.id] ?? { tabs: "standard", edge: "top" };
  const others = group.panels.filter((candidate) => candidate.id !== tabApi.id && !isHole(candidate.id));
  const styleOptions = ["standard", "segments", "title", "icons"].map((value) => ({ value, label: t(`tabs.kind.${value}`) }));
  const edgeOptions = ["top", "bottom", "left", "right"].map((value) => ({ value, label: t(`tabs.edge.${value}`) }));
  return {
    windowName: nameOfWindow(windowOfGroup(group)) ?? MainWindow,
    groupName: groupName(group.id) ?? "",
    panelName: tabApi.id,
    panelKind: tabApi.component,
    commands: {
      popout: { disabled: !panel || !canDetach(panel), run: () => panel && popOut(panel) },
      close: { run: () => tabApi.close() },
      close_others: { disabled: !others.length, run: () => others.forEach((other) => other.api.close()) },
      tabs_style: {
        hidden: Boolean(current.collapsed),
        value: current.tabs,
        choices: styleOptions,
        run: (tabs) => applyTabs(group, tabs, current.edge),
      },
      tabs_edge: {
        hidden: Boolean(current.collapsed),
        value: current.edge,
        choices: edgeOptions,
        run: (edge) => applyTabs(group, current.tabs, edge),
      },
    },
  };
}
provide("resolveTabContext", resolveTabContext);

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
  for (const dock of popoutDocks.values()) dock.hovered.value = null;
  for (const view of [window, ...popouts.values()]) view.document.body.classList.remove("strip-end-across", "strip-end-along");
}

function endDrag(event) {
  stopDragging();
  const view = windowOf(event);
  const beyond = event.clientX < 0 || event.clientY < 0 || event.clientX > view.innerWidth || event.clientY > heightOf(view);
  const released = !dropped && (outside || nearEdge || beyond);
  const panel = released && draggedPanel ? api.value.panels.find((candidate) => candidate.id === draggedPanel) : null;
  draggedPanel = null;
  if (panel) popOut(panel);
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

const DirectionOfVerb = {
  focus_left: "left",
  focus_right: "right",
  focus_up: "up",
  focus_down: "down",
};

let focusSeq = 0;
let lastHistoryStack = null;
const targetRecency = new Map();
const recordTargetFocus = (id) => {
  if (id) targetRecency.set(id, ++focusSeq);
};
watch(() => state.value.connected, (connected) => {
  if (!connected) lastHistoryStack = null;
});
function syncHistoryStack(target) {
  if (!state.value.connected) return;
  const stack = resolveHistoryStack(target, panels);
  if (!stack || stack === lastHistoryStack) return;
  lastHistoryStack = stack;
  client.request("historyStack", { stack }).catch(() => {});
}

function watchWindowFocus(view) {
  const doc = view.document;
  doc.documentElement.dataset.inputMode = "pointer";
  let lastPointer = null;
  const setInputMode = (mode) => {
    if (doc.documentElement.dataset.inputMode !== mode) doc.documentElement.dataset.inputMode = mode;
  };
  const onPointerMove = (event) => {
    if (!lastPointer) {
      lastPointer = { x: event.clientX, y: event.clientY };
      if (doc.documentElement.dataset.inputMode !== "keyboard") setInputMode("pointer");
      return;
    }
    if (Math.hypot(event.clientX - lastPointer.x, event.clientY - lastPointer.y) < 3) return;
    lastPointer = { x: event.clientX, y: event.clientY };
    setInputMode("pointer");
  };
  const onPointerDown = (event) => {
    lastPointer = { x: event.clientX, y: event.clientY };
    setInputMode("pointer");
    syncHistoryStack(event.target);
  };
  const onKeyDownCapture = (event) => {
    if (["Shift", "Control", "Alt", "Meta"].includes(event.key)) return;
    setInputMode("keyboard");
  };
  const onFocusIn = (event) => {
    const target = event.target;
    rememberPanelFocus(target);
    syncHistoryStack(target);
    const groupEl = target?.closest?.(".dv-groupview") ?? null;
    const inHeader = Boolean(target?.closest?.(".dv-tabs-and-actions-container"));
    const isScene = Boolean(target?.matches?.(".background-layer .scene"));
    if (groupEl) {
      const group = api.value?.groups.find((entry) => entry.element === groupEl);
      if (group) {
        recordTargetFocus(`${group.id}:${inHeader ? "header" : "content"}`);
        if (api.value.activeGroup !== group) group.api.setActive();
      }
    } else if (isScene) {
      recordTargetFocus("scene");
    }
  };
  const enterGroupContent = async (group) => {
    if (tabStyles[group.id]?.collapsed) await dockFor(view)?.toggle(group, false);
    await nextTick();
    focusPanelElement(group.element?.querySelector?.(".wgui-panel"));
  };
  const onKeydown = async (event) => {
    const target = event.target;
    if (event.altKey || event.ctrlKey || event.metaKey || isContextMenuOpen(view)) return;
    const groupEl = target?.closest?.(".dv-groupview");
    if (!groupEl) return;
    const group = api.value?.groups.find((entry) => entry.element === groupEl);
    if (!group) return;

    if (target.closest(".dv-tabs-and-actions-container")) {
      const action = headerNavigationAction(headerEdgeOf(groupEl), event.key);
      if (action) {
        event.preventDefault();
        event.stopPropagation();
        if (action === "enter") {
          const tab = target.closest(".panel-tab");
          const panel = tab?.dataset?.panelId && group.panels.find((entry) => entry.id === tab.dataset.panelId);
          if (panel && group.activePanel !== panel) panel.api.setActive();
          await enterGroupContent(group);
          return;
        }
        const items = headerItemsOf(groupEl);
        if (!items.length) return;
        const current = target.closest(".panel-tab, .header-action");
        const index = items.indexOf(current);
        let nextIndex = 0;
        if (action === "first") nextIndex = 0;
        else if (action === "last") nextIndex = items.length - 1;
        else nextIndex = ((index < 0 ? 0 : index) + (action === "next" ? 1 : -1) + items.length) % items.length;
        items[nextIndex]?.focus({ preventScroll: true });
        return;
      }
      const tab = target.closest(".panel-tab");
      if (!tab) return;
      const panel = tab.dataset?.panelId && group.panels.find((entry) => entry.id === tab.dataset.panelId);
      if (!panel) return;
      if (event.key === "Enter") {
        event.preventDefault();
        event.stopPropagation();
        if (group.activePanel !== panel) panel.api.setActive();
        await enterGroupContent(group);
      } else if (event.key === " ") {
        event.preventDefault();
        event.stopPropagation();
        const wasSelected = group.activePanel?.id === panel.id;
        if (!wasSelected) {
          panel.api.setActive();
          if (tabStyles[group.id]?.collapsed) await dockFor(view)?.toggle(group, false);
        } else {
          await dockFor(view)?.toggle(group, true);
        }
        nextTick(() => focusGroupHeader(group));
      } else if (event.key === "Delete" || event.key === "Backspace") {
        event.preventDefault();
        event.stopPropagation();
        panel.api.close();
        nextTick(() => focusGroupHeader(group));
      }
      return;
    }

    if (target.closest(".wgui-panel") && event.key === "Escape" && !event.defaultPrevented && !isEditableElement(target)) {
      if (focusGroupHeader(group)) {
        event.preventDefault();
        event.stopPropagation();
      }
    }
  };
  doc.addEventListener("pointermove", onPointerMove, { passive: true });
  doc.addEventListener("pointerdown", onPointerDown, true);
  doc.addEventListener("keydown", onKeyDownCapture, true);
  doc.addEventListener("focusin", onFocusIn);
  doc.addEventListener("keydown", onKeydown);
  return () => {
    doc.removeEventListener("pointermove", onPointerMove);
    doc.removeEventListener("pointerdown", onPointerDown, true);
    doc.removeEventListener("keydown", onKeyDownCapture, true);
    doc.removeEventListener("focusin", onFocusIn);
    doc.removeEventListener("keydown", onKeydown);
  };
}

function collectWindowTargets(view, { includeHeaders = false } = {}) {
  const ready = api.value;
  if (!ready) return [];
  const targets = [];
  for (const group of ready.groups) {
    if (windowOfGroup(group) !== view) continue;
    const active = group.activePanel;
    if (!active || isHole(active.id)) continue;
    const collapsed = Boolean(tabStyles[group.id]?.collapsed);
    if (includeHeaders) {
      const headerRect = group.element?.querySelector?.(".dv-tabs-and-actions-container")?.getBoundingClientRect();
      if (headerRect && headerRect.width > 1 && headerRect.height > 1) {
        targets.push({ id: `${group.id}:header`, kind: "header", group, rect: headerRect });
      }
      if (!collapsed) {
        const contentRect = group.element?.querySelector?.(".dv-content-container")?.getBoundingClientRect();
        if (contentRect && contentRect.width > 1 && contentRect.height > 1) {
          targets.push({ id: `${group.id}:content`, kind: "group", group, rect: contentRect });
        }
      }
    } else {
      const rect = group.element?.getBoundingClientRect();
      if (rect && rect.width > 1 && rect.height > 1) {
        targets.push({ id: group.id, kind: collapsed ? "header" : "group", group, rect });
      }
    }
  }
  const sceneCanvas = view.document.querySelector(".background-layer .scene");
  if (sceneCanvas) {
    let bestRect = null;
    let bestArea = 0;
    for (const empty of view.document.querySelectorAll(".area-empty")) {
      const rect = empty.getBoundingClientRect();
      const area = rect.width * rect.height;
      if (rect.width > 1 && rect.height > 1 && area > bestArea) {
        bestArea = area;
        bestRect = rect;
      }
    }
    if (bestRect) targets.push({ id: "scene", kind: "scene", element: sceneCanvas, rect: bestRect });
  }
  return targets;
}

function currentFocusTargetId(view, targets, includeHeaders = false) {
  const active = view.document.activeElement;
  if (active?.matches?.(".background-layer .scene")) return "scene";
  const groupEl = active?.closest?.(".dv-groupview");
  if (groupEl) {
    if (includeHeaders) {
      const inHeader = Boolean(active.closest(".dv-tabs-and-actions-container"));
      const preferred = targets.find((target) => target.group?.element === groupEl && target.kind === (inHeader ? "header" : "group"));
      const fallback = preferred ?? targets.find((target) => target.group?.element === groupEl);
      if (fallback) return fallback.id;
    } else {
      const matched = targets.find((target) => target.group?.element === groupEl);
      if (matched) return matched.id;
    }
  }
  const fallback = api.value?.activeGroup?.id;
  if (includeHeaders) {
    const matched = targets.find((target) => target.group?.id === fallback);
    return matched ? matched.id : null;
  }
  return targets.some((target) => target.id === fallback) ? fallback : null;
}

function handleNavVerb(verb, view) {
  if (verb === "ui_zoom_in") return stepUiZoom(1);
  if (verb === "ui_zoom_out") return stepUiZoom(-1);
  if (verb === "ui_zoom_reset") return resetUiZoom();
  const ready = api.value;
  if (!ready) return false;
  if (verb === "focus_search") {
    const groupEl = view.document.activeElement?.closest?.(".dv-groupview");
    const group = (groupEl && ready.groups.find((entry) => entry.element === groupEl)) ??
      (windowOfGroup(ready.activeGroup) === view ? ready.activeGroup : null);
    triggerPanelSearch(findActivePanelElement(view.document, group));
    return true;
  }
  if (verb === "next_tab" || verb === "prev_tab") {
    const groupEl = view.document.activeElement?.closest?.(".dv-groupview");
    const group = (groupEl && ready.groups.find((entry) => entry.element === groupEl)) ??
      (windowOfGroup(ready.activeGroup) === view ? ready.activeGroup : null);
    if (!group || group.panels.length < 2) return true;
    const inHeader = Boolean(view.document.activeElement?.closest?.(".dv-tabs-and-actions-container"));
    const step = verb === "next_tab" ? 1 : -1;
    const index = group.panels.indexOf(group.activePanel);
    const next = group.panels[(Math.max(0, index) + step + group.panels.length) % group.panels.length];
    next.api.setActive();
    nextTick(() => (inHeader ? focusGroupHeader(group) : focusPanelElement(group.element?.querySelector?.(".wgui-panel"))));
    return true;
  }
  const direction = DirectionOfVerb[verb];
  const active = view.document.activeElement;
  const header = direction && view.document.querySelector("header.titlebar");
  const windowHeader = windowHeaderTarget(header);
  if (header?.contains(active)) {
    if (!windowHeader?.current) return false;
    if (direction === "left" || direction === "right") {
      stepWindowHeader(windowHeader, direction);
      return true;
    }
  }
  if (direction) {
    const headerGroupEl = active?.closest?.(".dv-tabs-and-actions-container")?.closest?.(".dv-groupview");
    const headerGroup = headerGroupEl && ready.groups.find((entry) => entry.element === headerGroupEl);
    if (headerGroup) {
      const action = headerDirectionAction(headerEdgeOf(headerGroupEl), direction);
      if (action === "prev" || action === "next") {
        const items = headerItemsOf(headerGroupEl);
        const index = items.indexOf(active.closest(".panel-tab, .header-action"));
        const nextIndex = index + (action === "next" ? 1 : -1);
        if (index >= 0 && nextIndex >= 0 && nextIndex < items.length) {
          items[nextIndex].focus({ preventScroll: true });
          return true;
        }
      } else if (action === "enter" && !tabStyles[headerGroup.id]?.collapsed) {
        focusPanelElement(headerGroupEl.querySelector(".wgui-panel"));
        return true;
      }
    }
  }
  const includeHeaders = Boolean(direction);
  const targets = collectWindowTargets(view, { includeHeaders });
  if (windowHeader && (direction === "up" || windowHeader.current)) targets.push(windowHeader);
  const currentId = windowHeader?.current ? windowHeader.id : currentFocusTargetId(view, targets, includeHeaders);
  const target = direction
    ? pickDirectionalTarget(targets, currentId, direction, { recency: targetRecency })
    : pickCyclicTarget(targets, currentId, verb === "focus_next_panel" ? 1 : -1);
  if (!target) return true;
  if (target.kind === "window-header") {
    const source = targets.find(({ id }) => id === currentId);
    const focused = source?.group?.element.contains(active) && active.getBoundingClientRect();
    focusWindowHeader(target, focused?.width ? focused : source?.rect);
    return true;
  }
  if (target.kind === "scene") {
    target.element.focus({ preventScroll: true });
    return true;
  }
  if (ready.activeGroup !== target.group) (target.group.activePanel ?? target.group).api.setActive();
  if (target.kind === "header") {
    nextTick(() => focusGroupHeader(target.group));
    return true;
  }
  nextTick(() => focusPanelElement(target.group.element?.querySelector?.(".wgui-panel")));
  return true;
}

const listeners = { dragstart: startDrag, dragover: trackPosition, dragleave: leaveWindow, drop: markDropped, dragend: endDrag, pointermove: clearStaleDrag };
let stageObserver = null;
let stopContextMenu = null;
let stopSyncBinds = null;
let stopWebKeybinds = null;
let stopWindowFocus = null;
let stopWindowCommands = null;
let stopScreenshots = null;

async function handleScreenshotRequest(message) {
  try {
    const windows = [{ name: MainWindow, width: window.innerWidth, height: window.innerHeight }];
    for (const [name, target] of popouts) {
      if (!target.closed) windows.push({ name, width: target.innerWidth, height: target.innerHeight });
    }
    const openPanels = [];
    for (const panel of api.value?.panels ?? []) {
      if (isHole(panel.id)) continue;
      const group = panel.group;
      const winName = nameOfWindow(windowOfGroup(group)) ?? MainWindow;
      const active = group?.activePanel?.id === panel.id;
      const collapsed = Boolean(tabStyles[group?.id]?.collapsed);
      let rect = null;
      if (active && !collapsed) {
        const panelEl = group?.element?.querySelector?.(`.wgui-panel[data-wgui-panel-id="${CSS.escape(panel.id)}"]`);
        const contentRect = panelEl?.getBoundingClientRect?.();
        const groupRect = group?.element?.getBoundingClientRect?.();
        if (contentRect && contentRect.width > 0 && contentRect.height > 0 && groupRect && groupRect.width > 0 && groupRect.height > 0) {
          rect = { x: groupRect.left, y: groupRect.top, width: groupRect.width, height: groupRect.height };
        }
      }
      openPanels.push({ id: panel.id, kind: panel.api.component, window: winName, active, collapsed, rect });
    }

    const resolved = resolveScreenshotTarget({ target: message.target ?? "", windows, panels: openPanels, mainWindow: MainWindow });
    const winMeta = windows.find((entry) => entry.name === resolved.window);
    const captureRect = resolveCaptureRect(resolved.rect, message.rect ?? null, winMeta);
    const targetWindow = trackedWindows.get(resolved.window) ?? (resolved.window === MainWindow ? window : popouts.get(resolved.window));
    if (!targetWindow?.wguiCapture?.save) {
      throw new Error(`Window '${resolved.window}' does not support Electron screenshot capture`);
    }
    await new Promise((resolve) => (targetWindow.requestAnimationFrame ?? window.requestAnimationFrame)(resolve));
    const saved = await targetWindow.wguiCapture.save({ path: message.path, rect: captureRect });
    client.request("screenshotResult", { id: message.id, ok: true, path: saved.path, width: saved.width, height: saved.height }).catch(() => {});
  } catch (error) {
    client.request("screenshotResult", { id: message.id, ok: false, error: error?.message ?? String(error) }).catch(() => {});
  }
}
function contextMenuOptions(targetView = window) {
  return {
    contextMenus: state.value.contextMenus,
    baseContext: {
      windowName: nameOfWindow(targetView) ?? MainWindow,
      selected: state.value.selected,
      selectedPath: state.value.selectedPath ?? "",
      ready: Boolean(api.value) && panelsLoaded.value && state.value.connected,
    },
  };
}

const followCtrl = (event) => (areaDock.tearing.value = event.ctrlKey);
const releaseCtrl = () => (areaDock.tearing.value = false);
const markUnloading = () => (unloading = true);
onMounted(() => {
  setPanelRevealer(reveal);
  watchInput(window);
  stopWindowCommands = client.onWindowCommand((windowName, command) => {
    const target = trackedWindows.get(windowName) ?? (windowName === MainWindow ? window : popouts.get(windowName));
    if (!target) return;
    if (command === "minimize") target.wguiWindow?.minimize();
    else if (command === "maximize") target.wguiWindow?.maximize();
    else if (command === "close") (target.wguiWindow ?? target).close();
  });
  stopScreenshots = client.onScreenshot((message) => { void handleScreenshotRequest(message); });
  stopSyncBinds = syncRouterBinds(client);
  stopWebKeybinds = watchWebKeybinds(window, (verb) => handleNavVerb(verb, window));
  stopWindowFocus = watchWindowFocus(window);
  stopContextMenu = watchContextMenu(window, tControls, () => contextMenuOptions(window));
  window.addEventListener("keydown", followCtrl, true);
  window.addEventListener("keyup", followCtrl, true);
  window.addEventListener("blur", releaseCtrl);
  window.addEventListener("beforeunload", markUnloading, true);
  watchDrags(document);
});
onUnmounted(() => {
  setPanelRevealer(null);
  stopContextMenu?.();
  stopContextMenu = null;
  stopWindowFocus?.();
  stopWindowFocus = null;
  stopWebKeybinds?.();
  stopWebKeybinds = null;
  stopSyncBinds?.();
  stopSyncBinds = null;
  stopWindowCommands?.();
  stopWindowCommands = null;
  stopScreenshots?.();
  stopScreenshots = null;
  closeContextMenu();
  window.removeEventListener("keydown", followCtrl, true);
  window.removeEventListener("keyup", followCtrl, true);
  window.removeEventListener("blur", releaseCtrl);
  window.removeEventListener("beforeunload", markUnloading, true);
  unwatchDrags(document);
  stageObserver?.disconnect();
});
</script>

<template>
  <main class="workspace areas-mode" :class="[mainChrome.className, { layered: gaps.has(MainWindow), dragging }]">
    <WindowFrame
      :target="mainWindow"
      :name="MainWindow"
      :title-bar="mainChrome.titleBar"
      :controls-in-tabs="Boolean(mainChrome.tabGroup)"
      :fallback-controls="Boolean(mainChrome.fallbackControls)"
      :ready="Boolean(api) && panelsLoaded"
      :show-underlay="gaps.has(MainWindow)"
      :connection="connection"
    />
    <section ref="stage" class="stage" @pointerdown.capture="areaDock.holdGroups($event)">
      <DockviewVue class="dock" :theme="theme" dnd-strategy="html5" :dnd-edges="false" :popout-url="popoutUrl" @ready="api = $event.api">
        <template v-for="(panel, kind) in panels" #[`panel-${kind}`]="{ api: view }">
          <div tabindex="-1" class="wgui-panel" :data-wgui-package="panel.packageName" :data-wgui-panel="kind" :data-wgui-panel-id="view.id">
            <component :is="panel.view" :panel="view.id" />
          </div>
        </template>
        <template #panel-hole><div /></template>
        <template #watermark><span /></template>
        <template #defaultTab="{ api: tab }">
          <PanelTab :api="tab" :icon="panels[tab.component]?.icon" @toggle="dockFor(windowOfGroup(tab.group))?.toggle(tab.group, $event)" />
        </template>
        <template #prefixHeaderActions="{ group }">
          <PanelHeaderBar v-if="groupZoneItems(group, 'left').length" :items="groupZoneItems(group, 'left')" :context="groupHeaderContext(group)" />
        </template>
        <template #leftHeaderActions="{ group }">
          <PanelHeaderBar v-if="groupZoneItems(group, 'center').length" :items="groupZoneItems(group, 'center')" :context="groupHeaderContext(group)" />
        </template>
        <template #rightHeaderActions="{ group }">
          <PanelHeaderBar :items="groupZoneItems(group, 'right')" :context="groupHeaderContext(group)"
            :window-controls="tabWindowControls.get(group.id)" />
        </template>
      </DockviewVue>
      <AreaLayer :dock="areaDock" />
    </section>
    <Teleport v-for="[name, target] in popouts" :key="name" :to="target.document.body">
      <WindowFrame
        :target="target"
        :name="name"
        :title-bar="popoutChrome.get(name)?.titleBar"
        :controls-in-tabs="Boolean(popoutChrome.get(name)?.tabGroup)"
        :fallback-controls="Boolean(popoutChrome.get(name)?.fallbackControls)"
        ready
        :show-underlay="gaps.has(name) && !isEmptyRequestedWindow(name)"
        :connection="connection"
      />
      <div v-if="popoutDocks.has(name)" class="popout-area-stage">
        <AreaLayer :dock="popoutDocks.get(name)" />
        <button v-if="isEmptyRequestedWindow(name)" type="button" class="empty-window-open-panel"
          :disabled="!state.connected || !popoutDocks.get(name).freePlace() || !Object.keys(panels).length"
          @click="pickWindowPanel($event, target)">
          {{ t("window.open_panel") }}
        </button>
      </div>
    </Teleport>
    <component
      v-for="(floating, kind) in floatingViews"
      :key="kind"
      :is="floating.view"
      :package-name="floating.packageName"
      :ready="Boolean(api) && panelsLoaded && state.connected"
    />
    <ContextMenu
      v-if="activeContextMenu"
      :x="activeContextMenu.x"
      :y="activeContextMenu.y"
      :items="activeContextMenu.items"
      :target="activeContextMenu.target"
      :label="activeContextMenu.label"
      :min-width="activeContextMenu.minWidth"
      :initial-index="activeContextMenu.initialIndex"
      :anchor="activeContextMenu.anchor"
      :context="activeContextMenu.context"
      @dismiss="closeContextMenu($event)"
    />
  </main>
</template>
