<script setup>
import { computed, nextTick, onMounted, onUnmounted, provide, reactive, ref, shallowReactive, shallowRef, watch, watchEffect } from "vue";
import {
  areaSides,
  boxesOverlap,
  createStage,
  defaultEdge,
  fillGroupBoxes,
  inferAreaLinks,
  layoutWindows,
  presetBoxes,
  scaleAreas,
  sideBox,
  updateAreaLinks,
} from "../packages/panes/src/index.ts";
import { floatingViews, loadViews, panels, panelsLoaded, PanelMinimum, panelStatuses, panelTitles, setPanelRevealer, titleBarWidgets } from "./registry.js";
import WindowFrame from "./WindowFrame.vue";
import WorkspaceStage from "./WorkspaceStage.vue";
import ContextMenu from "./controls/ContextMenu.vue";
import { activeContextMenu, closeContextMenu, isContextMenuOpen, isEditableElement, openContextMenu, watchContextMenu } from "./controls/contextMenu.js";
import { syncRouterBinds, watchWebKeybinds } from "./controls/keybinds.js";
import { client } from "./client.js";
import { cssLength } from "./cssLength.js";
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
import { useClient } from "./useClient.js";
import { collectBarWidgets, combineWindowTitleBar, resolveTitleBar } from "./titleBarActions.js";
import { getZoomFactor, resetUiZoom, stepUiZoom, themeWindow } from "./theme.js";
import { localeLoaded, localeWindow, panelTitle, useLocale } from "./locale.js";
import { resolveCaptureRect, resolveScreenshotTarget } from "./screenshot.js";

const StripVariable = "--wgui-tabs-height";
const state = useClient();
const ready = ref(false);
const dragging = ref(false);
const mainStageComponent = ref(null);
const mainStageEl = computed(() => mainStageComponent.value?.el ?? null);
const parkingEl = ref(null);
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

// Persistent explicit workspace model: groups (keyed by persistent Lattice group name) and open panel instances.
const groups = reactive(new Map()); // id -> { id, window, panels: string[], activePanel: string | null, tabs, edge }
const openPanels = reactive(new Map()); // id -> { id, kind, group }
const activeGroupId = ref(null);
const groupHosts = shallowReactive(new Map()); // groupId -> HTMLElement (Teleport target)
const groupEls = new Map(); // groupId -> HTMLElement (.area-group)
const previewFolds = reactive(new Map()); // groupId -> { collapsed, tabs, edge }

const secondaryWindows = shallowReactive(new Map()); // name -> { name, view, stage, stageEl, observer, cleanups }
const gaps = reactive(new Map());
const openingWindows = new Set();
const closingWindows = new Set();
const trackedWindows = new Map();
const appliedWindowRevisions = new WeakMap();
const MainWindow = "main";
const EmptyLayout = { windows: [{ name: MainWindow, root: { background: true, weight: 1 } }] };
let saveTimer = 0;
const SaveDelayMs = 400;
const ResizeWaitMs = 500;
const popoutUrl = new URL("popout.html", location.href).href;
const layoutSignature = computed(() => JSON.stringify(state.value.layout));
const openPanelList = computed(() => [...openPanels.values()].filter((panel) => panels[panel.kind]));

function createStageBinding(windowName, getEl) {
  const controller = createStage({
    minimumWidth: PanelMinimum.width,
    minimumHeight: PanelMinimum.height,
    snapReach: () => state.value.snapPx,
    getStyle: (id) => {
      const group = groups.get(id);
      if (!group) return undefined;
      return { tabs: group.tabs, edge: group.edge };
    },
    requestFold,
    onFoldPreview: (folds) => {
      const next = new Map(folds.map((entry) => [entry.group, entry]));
      for (const key of [...previewFolds.keys()]) {
        if (!next.has(key)) previewFolds.delete(key);
      }
      for (const [key, entry] of next) {
        if (groups.get(key)?.window === windowName) previewFolds.set(key, entry);
      }
    },
    onChange: scheduleSave,
  });
  const snapshot = shallowRef(controller.getSnapshot());
  const stop = controller.subscribe(() => {
    snapshot.value = controller.getSnapshot();
    const emptyCount = snapshot.value.empties.length;
    if (emptyCount) gaps.set(windowName, emptyCount);
    else gaps.delete(windowName);
  });
  const resize = () => {
    const el = getEl();
    if (el?.clientWidth && el.clientHeight) controller.resized(el.clientWidth, el.clientHeight);
  };
  return { controller, snapshot, stop, resize };
}

const mainStage = createStageBinding(MainWindow, () => mainStageEl.value);

function defaultGroup(kind) {
  return panels[kind]?.group ?? "unassigned";
}

function allocateGroupName(preferred) {
  return preferred && !groups.has(preferred) ? preferred : `group-${crypto.randomUUID()}`;
}

function stageForWindowName(windowName) {
  return windowName === MainWindow ? mainStage : secondaryWindows.get(windowName)?.stage ?? null;
}

function allStages() {
  return [[MainWindow, mainStage], ...[...secondaryWindows].map(([n, w]) => [n, w.stage])];
}

function isGroupCollapsed(groupId) {
  const group = groups.get(groupId);
  return Boolean(group && stageForWindowName(group.window)?.snapshot.value.areas.find((a) => a.group === groupId)?.collapsed);
}

function viewForWindowName(windowName) {
  return windowName === MainWindow ? window : secondaryWindows.get(windowName)?.view ?? null;
}

function nameOfWindow(target) {
  if (target === window) return MainWindow;
  for (const [name, entry] of secondaryWindows) {
    if (entry.view === target) return name;
  }
  return null;
}

function stageElementForWindow(windowName) {
  return windowName === MainWindow ? mainStageEl.value : secondaryWindows.get(windowName)?.stageEl?.el ?? null;
}

function registerGroupHost(groupId, el, prev) {
  if (el) groupHosts.set(groupId, el);
  else if (!prev || groupHosts.get(groupId) === prev) groupHosts.delete(groupId);
}

function registerGroupEl(groupId, el, prev) {
  if (el) groupEls.set(groupId, el);
  else if (!prev || groupEls.get(groupId) === prev) groupEls.delete(groupId);
}

function ensureGroup(id, windowName, { tabs = "standard", edge = defaultEdge(tabs) } = {}) {
  let group = groups.get(id);
  if (!group) {
    group = { id, window: windowName, panels: [], activePanel: null, tabs, edge };
    groups.set(id, group);
  } else {
    group.window = windowName;
  }
  return group;
}

function removePanelFromGroup(panelId) {
  const panel = openPanels.get(panelId);
  if (!panel) return null;
  const group = groups.get(panel.group);
  if (!group) return null;
  const index = group.panels.indexOf(panelId);
  if (index >= 0) group.panels.splice(index, 1);
  if (group.activePanel === panelId) {
    group.activePanel = group.panels[Math.min(index, group.panels.length - 1)] ?? null;
  }
  if (!group.panels.length) {
    groups.delete(group.id);
    if (activeGroupId.value === group.id) activeGroupId.value = firstGroupIn(group.window)?.id ?? null;
    stageForWindowName(group.window)?.controller.removeGroup(group.id);
  }
  return group.id;
}

function closePanel(panelId) {
  if (!openPanels.has(panelId)) return;
  openPanels.delete(panelId);
  removePanelFromGroup(panelId);
  delete panelTitles[panelId];
  delete panelStatuses[panelId];
  if (!arranging && !closingFromTree) client.request("removePanel", { name: panelId }).catch(() => {});
}

function selectGroup(groupId) {
  if (groups.has(groupId)) activeGroupId.value = groupId;
}

function selectPanel(groupId, panelId) {
  const group = groups.get(groupId);
  if (!group || !group.panels.includes(panelId)) return;
  activeGroupId.value = groupId;
  if (group.activePanel !== panelId) {
    group.activePanel = panelId;
    scheduleSave();
  }
}

async function toggleGroupFold(groupId, wasSelected) {
  const group = groups.get(groupId);
  if (!group) return false;
  return await (stageForWindowName(group.window)?.controller.toggleFold(groupId, group, wasSelected) ?? false);
}

const { t } = useLocale("wgui", "shell");
const { t: tControls } = useLocale("wgui", "controls");
const connection = computed(() => {
  if (state.value.errorCode === "NoAddress") return { online: false, text: t("connection.no_address") };
  if (state.value.error) return { online: false, text: state.value.error };
  if (!state.value.connected) return { online: false, text: t("connection.offline") };
  return { online: true, text: t("connection.online", { count: state.value.nodes.length }) };
});

function firstGroupIn(windowName) {
  for (const group of groups.values()) {
    if (group.window === windowName) return group;
  }
  return null;
}

function placePanelInModel(name, kind, groupId, windowName, { insertAt, activate = true } = {}) {
  const existing = openPanels.get(name);
  if (existing && existing.group !== groupId) removePanelFromGroup(name);
  const group = ensureGroup(groupId, windowName);
  if (!group.panels.includes(name)) {
    const pos = insertAt !== undefined ? Math.max(0, Math.min(insertAt, group.panels.length)) : group.panels.length;
    group.panels.splice(pos, 0, name);
  }
  if (activate || !group.activePanel) group.activePanel = name;
  openPanels.set(name, { id: name, kind, group: groupId });
  activeGroupId.value = groupId;
}

function open(component, { windowName = MainWindow, emptyId = null, groupId = null } = {}) {
  if (!ready.value || !panels[component]) return null;
  const stage = stageForWindowName(windowName);
  const name = `${component}-${nextId++}`;
  let targetGroup = groupId;
  let needsFullAdopt = false;
  let targetEmpty = emptyId;

  if (!targetGroup) {
    if (!targetEmpty) {
      targetEmpty = stage?.controller.freePlace()?.id ?? null;
    }
    if (targetEmpty) {
      targetGroup = allocateGroupName(defaultGroup(component));
    } else {
      const active = groups.get(activeGroupId.value);
      const fallback = (active?.window === windowName ? active : null) ?? firstGroupIn(windowName);
      if (fallback) {
        targetGroup = fallback.id;
      } else {
        targetGroup = allocateGroupName(defaultGroup(component));
        needsFullAdopt = true;
      }
    }
  }

  placePanelInModel(name, component, targetGroup, windowName);
  if (targetEmpty) {
    stage?.controller.placeInEmpty(targetEmpty, targetGroup);
  } else if (needsFullAdopt && stage) {
    const el = stageElementForWindow(windowName);
    const w = el?.clientWidth || MinimumWindowWidth;
    const h = el?.clientHeight || MinimumWindowHeight;
    stage.controller.adopt([{ id: targetGroup, x: 0, y: 0, w, h }], { size: { width: w, height: h }, inferLinks: true });
  }

  client.request("addPanel", { name, kind: component, group: targetGroup, window: windowName }).catch((failure) => {
    console.warn("panel was not created", failure.message);
    closePanel(name);
  });
  return openPanels.get(name) ?? null;
}

function reveal(kind, { open: shouldOpen = true, focus = false, target = mainWindow } = {}) {
  if (!ready.value || !panels[kind]) return;
  const targetWindowName = nameOfWindow(target) ?? MainWindow;
  const previousGroupId = activeGroupId.value;
  const matching = [...openPanels.values()].filter((panel) => panel.kind === kind);
  let panel = matching.find((candidate) => groups.get(candidate.group)?.window === targetWindowName) ?? matching[0] ?? null;

  if (panel) {
    const group = groups.get(panel.group);
    const ownerView = viewForWindowName(group?.window ?? MainWindow);
    if (ownerView !== target) ownerView?.focus();
    group.activePanel = panel.id;
    if (focus) activeGroupId.value = group.id;
  } else if (shouldOpen) {
    if (targetWindowName !== MainWindow) {
      panel = open(kind, { windowName: targetWindowName });
    } else {
      const preferredGroupId = defaultGroup(kind);
      if (groups.has(preferredGroupId)) {
        panel = open(kind, { windowName: MainWindow, groupId: preferredGroupId });
        scheduleSave();
      } else {
        panel = open(kind, { windowName: MainWindow });
      }
    }
  }
  if (!panel) return;
  const group = groups.get(panel.group);
  if (!group) return;
  const collapsed = isGroupCollapsed(group.id);

  if (focus) {
    activeGroupId.value = group.id;
    const enter = () => focusPanelElement(findActivePanelElement(viewForWindowName(group.window)?.document, groupEls.get(group.id)));
    if (collapsed) void toggleGroupFold(group.id, false).then(() => nextTick(enter));
    else nextTick(enter);
  } else {
    if (collapsed) void toggleGroupFold(group.id, false);
    if (previousGroupId && previousGroupId !== group.id && groups.get(previousGroupId)?.window === group.window) {
      activeGroupId.value = previousGroupId;
    }
  }
}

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

const windowControlsItems = computed(() => (windowDefaultBar.value
  ? [...windowDefaultBar.value.zones.left, ...windowDefaultBar.value.zones.center, ...windowDefaultBar.value.zones.right]
  : []));

function groupZoneItems(groupId, zone) {
  const group = groups.get(groupId);
  if (!group) return [];
  const stage = stageForWindowName(group.window);
  const area = stage?.snapshot.value.areas.find((a) => a.group === groupId);
  if (area?.collapsed || previewFolds.has(groupId)) return [];
  const activePanel = openPanels.get(group.activePanel);
  return [
    ...(activePanel ? panelBars.value.get(activePanel.kind)?.zones[zone] ?? [] : []),
    ...(groupBars.value.get(groupId)?.zones[zone] ?? []),
  ];
}

function windowControlsContext(target) {
  return {
    windowName: nameOfWindow(target) ?? MainWindow,
    ready: ready.value && panelsLoaded.value && state.value.connected,
    connection: connection.value,
  };
}

function groupHeaderContext(groupId) {
  const group = groups.get(groupId);
  const activePanel = openPanels.get(group?.activePanel);
  return {
    windowName: group?.window ?? MainWindow,
    groupName: groupId,
    panelName: activePanel?.id ?? "",
    panelKind: activePanel?.kind ?? "",
    selected: state.value.selected,
    selectedPath: state.value.selectedPath ?? "",
    ready: ready.value && panelsLoaded.value && state.value.connected,
    connection: connection.value,
  };
}

function windowChrome(name, target, stageSnapshot) {
  const ownBar = titleBars.value.get(name);
  const useDefaultBar = Boolean(target?.wguiWindow) && state.value.connected && Boolean(windowDefaultBar.value);
  if (ownBar) {
    return {
      titleBar: combineWindowTitleBar(ownBar, windowDefaultBar.value, useDefaultBar),
      fallbackControls: Boolean(target?.wguiWindow) && !useDefaultBar && !ownBar.zones.right.length,
      className: "",
    };
  }
  if (!target?.wguiWindow) return { className: "window-without-header" };
  const area = stageSnapshot?.areas.reduce((right, candidate) =>
    candidate.y === 0 && (!right || candidate.x > right.x) ? candidate : right, null);
  const group = area?.group ? groups.get(area.group) : null;
  if (group && area.w >= PanelMinimum.width && !area.collapsed && (group.edge ?? "top") === "top" && group.tabs !== "none") {
    return { tabGroup: group.id, className: "window-without-header" };
  }
  return {
    titleBar: useDefaultBar ? windowDefaultBar.value : null,
    fallbackControls: !useDefaultBar,
    className: "window-with-compact-header",
  };
}

const mainChrome = computed(() => windowChrome(MainWindow, window, mainStage.snapshot.value));
const popoutChrome = computed(() => new Map([...secondaryWindows].map(([name, win]) =>
  [name, windowChrome(name, win.view, win.stage.snapshot.value)])));

const tabWindowControls = computed(() => {
  const controls = new Map();
  const items = state.value.connected ? windowControlsItems.value : [];
  const attach = (chrome, target) => {
    if (chrome.tabGroup && target) controls.set(chrome.tabGroup, { target, items, context: windowControlsContext(target) });
  };
  attach(mainChrome.value, window);
  for (const [name, chrome] of popoutChrome.value) {
    attach(chrome, secondaryWindows.get(name)?.view);
  }
  return controls;
});

function requestedWindow(name) {
  return state.value.windows.find((entry) => entry.name === name && entry.openWhenEmpty);
}

function isEmptyRequestedWindow(name) {
  const win = secondaryWindows.get(name);
  return Boolean(requestedWindow(name) && win?.stage.snapshot.value.areas.every(({ group }) => group === null));
}

function pickWindowPanel(event, windowName) {
  const anchor = event.currentTarget;
  const { left, bottom } = anchor.getBoundingClientRect();
  const items = Object.values(panels).map((panel) => ({
    label: panelTitle(panel), action: () => open(panel.kind, { windowName }),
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

function waitForWindowLoad(child) {
  if (child.location.href === popoutUrl && child.document.readyState === "complete") return Promise.resolve();
  return new Promise((resolve) => child.addEventListener("load", resolve, { once: true }));
}

function copyNonThemeStyles(fromDoc, toDoc) {
  const prefix = `${location.origin}/styles/`;
  for (const node of fromDoc.head.querySelectorAll('style:not([data-wgui-fonts]), link[rel="stylesheet"]')) {
    if (node.tagName === "LINK" && node.href?.startsWith(prefix)) continue;
    const copy = toDoc.createElement(node.tagName);
    if (node.tagName === "LINK") {
      copy.rel = "stylesheet";
      copy.href = node.href;
    } else {
      copy.textContent = node.textContent;
    }
    toDoc.head.append(copy);
  }
}

async function openSecondaryWindow(name, { geometry, rectangles = [], inferLinks = false, saved, plan } = {}) {
  if (secondaryWindows.has(name) || openingWindows.has(name)) return secondaryWindows.get(name) ?? null;
  openingWindows.add(name);
  try {
    const geom = geometry ?? nativeWindowGeometry(saved);
    const dims = dimensions(name, saved);
    const width = geom.width ?? dims.width;
    const height = geom.height ?? dims.height;
    const left = geom.x ?? window.screenX + 32;
    const top = geom.y ?? window.screenY + 48;
    const child = window.open(popoutUrl, "", `left=${left},top=${top},width=${width},height=${height}`);
    if (!child) throw new Error(`Could not open window '${name}'`);
    await waitForWindowLoad(child);
    copyNonThemeStyles(document, child.document);
    themeWindow(child);
    localeWindow(child);
    child.document.body.className = "workspace area-popout";
    child.wguiWindow?.setName(name);
    if (plan) child.wguiWindow?.restore({ state: plan.state, monitor: plan.monitor });
    else if (saved) child.wguiWindow?.restore({ ...geom, width, height });

    const stage = createStageBinding(name, () => entry.stageEl?.el ?? null);
    const onKey = (event) => stage.controller.setTearing(event.ctrlKey);
    const onBeforeUnload = () => {
      if (activeContextMenu.value?.view === child) closeContextMenu();
      closeSecondaryWindow(name, { fromCloseEvent: true });
    };
    const entry = {
      name,
      view: child,
      stage,
      stageEl: null,
      observer: null,
      cleanups: [
        watchDrags(child.document),
        watchInput(child),
        watchWebKeybinds(child, (verb) => handleNavVerb(verb, child)),
        watchWindowFocus(child),
        watchContextMenu(child, tControls, () => contextMenuOptions(child)),
      ],
      onBeforeUnload,
    };
    child.addEventListener("keydown", onKey, true);
    child.addEventListener("keyup", onKey, true);
    child.addEventListener("beforeunload", onBeforeUnload, { once: true });
    entry.cleanups.push(() => {
      child.removeEventListener("keydown", onKey, true);
      child.removeEventListener("keyup", onKey, true);
      child.removeEventListener("beforeunload", onBeforeUnload);
    });
    secondaryWindows.set(name, entry);
    trackWindow(name, child);

    await nextTick();
    const el = entry.stageEl?.el;
    if (el) {
      const stageWidth = el.clientWidth || width;
      const stageHeight = el.clientHeight || height;
      const initialRects = plan
        ? scaleAreas(plan.rectangles, { width: plan.width, height: plan.height }, { width: stageWidth, height: stageHeight })
        : rectangles;
      stage.controller.adopt(initialRects, { size: { width: stageWidth, height: stageHeight }, inferLinks });
      const observer = new child.ResizeObserver(() => stage.resize());
      observer.observe(el);
      entry.observer = observer;
    }
    child.wguiWindow?.show?.();
    return entry;
  } catch (failure) {
    if (!arranging && !unloading && saved?.openWhenEmpty) {
      console.warn("window could not be opened", failure.message);
      await removeRequestedWindow(name);
    }
    return null;
  } finally {
    openingWindows.delete(name);
  }
}

function closeSecondaryWindow(name, { fromCloseEvent = false } = {}) {
  const entry = secondaryWindows.get(name);
  if (!entry) return;
  entry.observer?.disconnect();
  entry.cleanups.forEach((fn) => fn?.());
  entry.stage.stop();
  secondaryWindows.delete(name);
  gaps.delete(name);
  if (trackedWindows.get(name) === entry.view) trackedWindows.delete(name);

  if (!arranging && !unloading) {
    for (const panel of [...openPanels.values()]) {
      if (groups.get(panel.group)?.window === name) closePanel(panel.id);
    }
    for (const group of [...groups.values()]) {
      if (group.window === name) groups.delete(group.id);
    }
    if (requestedWindow(name)) void removeRequestedWindow(name);
  }

  if (!fromCloseEvent && !entry.view.closed) {
    entry.view.removeEventListener("beforeunload", entry.onBeforeUnload);
    if (entry.view.wguiWindow) entry.view.wguiWindow.close();
    else entry.view.close();
  }
}

function closeLayoutPopouts() {
  for (const name of [...secondaryWindows.keys()]) closeSecondaryWindow(name);
  return Promise.resolve();
}

function openRequestedWindows() {
  const { windows, connected } = state.value;
  for (const name of closingWindows) {
    if (!windows.some((entry) => entry.name === name)) closingWindows.delete(name);
  }
  if (arranging || !composed || !connected || !mainStageEl.value) return;
  for (const saved of windows) {
    if (saved.openWhenEmpty && !secondaryWindows.has(saved.name) && !openingWindows.has(saved.name) && !closingWindows.has(saved.name)) {
      void openSecondaryWindow(saved.name, { saved });
    }
  }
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

function nativeWindowGeometry({ position, placed = true, size, state: winState } = {}) {
  const [x, y] = position ?? [];
  const [width, height] = size ?? [];
  return {
    ...(placed && Number.isFinite(x) && Number.isFinite(y) ? { x, y } : {}),
    ...(width > 0 && height > 0 ? { width, height } : {}),
    ...(winState ? { state: winState } : {}),
  };
}

function arrangeTree(placements, active, geometry = new Map(), layoutChanges, foldMetrics) {
  const windows = [...placements].map(([name, winGroups]) => ({
    name,
    groups: [...winGroups].map(([groupName, groupPanels]) => ({
      name: groupName, panels: groupPanels, active: active.get(groupName) ?? groupPanels[0] ?? "", geometry: geometry.get(groupName),
    })),
  }));
  return client.request("arrangeTree", {
    windows,
    layoutEdits: appliedEdits,
    layoutRevision: state.value.layout?.revision ?? 0,
    layoutChanges,
    foldMetrics,
  });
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
  const width = mainStageEl.value?.clientWidth || window.innerWidth;
  const height = mainStageEl.value?.clientHeight || window.innerHeight;
  if (name === MainWindow) return { width, height };
  const [savedWidth, savedHeight] = saved?.size ?? [];
  return {
    width: savedWidth > 0 ? savedWidth : Math.max(MinimumWindowWidth, Math.round(width * 0.65)),
    height: savedHeight > 0 ? savedHeight : Math.max(MinimumWindowHeight, Math.round(height * 0.75)),
  };
}

async function renderWindows(windows, live, activeSet) {
  const { width, height } = dimensions(MainWindow);
  const liveKinds = new Map(live.map(({ name, kind }) => [name, kind]));
  groups.clear();
  openPanels.clear();
  previewFolds.clear();
  gaps.clear();

  const populateWindow = (windowName, boxes) => {
    for (const box of boxes) {
      const views = (box.views ?? []).filter((panelId) => panels[liveKinds.get(panelId)]);
      if (!views.length) continue;
      const tabs = box.tabs ?? "standard";
      const edge = box.edge ?? defaultEdge(tabs);
      const activePanel = views.find((name) => activeSet.has(name)) ?? views[0];
      groups.set(box.id, { id: box.id, window: windowName, panels: [...views], activePanel, tabs, edge });
      for (const panelId of views) {
        openPanels.set(panelId, { id: panelId, kind: liveKinds.get(panelId), group: box.id });
      }
    }
  };

  const main = windows.find(({ name }) => name === MainWindow) ?? { name: MainWindow, rectangles: [] };
  const mainBoxes = main.rectangles ?? presetBoxes(main, width, height);
  populateWindow(MainWindow, mainBoxes);
  mainStage.controller.adopt(
    mainBoxes.filter((box) => groups.has(box.id)).map((box) => ({ ...box })),
    { size: { width, height }, inferLinks: main.inferLinks ?? !main.rects },
  );

  for (const winLayout of windows) {
    if (winLayout.name === MainWindow) continue;
    const saved = state.value.windows.find((entry) => entry.name === winLayout.name);
    const dims = dimensions(winLayout.name, saved);
    const boxes = winLayout.rectangles ?? presetBoxes(winLayout, dims.width, dims.height);
    populateWindow(winLayout.name, boxes);
    const activeBoxes = boxes.filter((box) => groups.has(box.id));
    if (activeBoxes.length || saved?.openWhenEmpty) {
      await openSecondaryWindow(winLayout.name, {
        saved,
        plan: {
          name: winLayout.name,
          monitor: winLayout.monitor,
          state: saved?.state,
          rectangles: activeBoxes,
          width: dims.width,
          height: dims.height,
        },
        inferLinks: winLayout.inferLinks ?? !winLayout.rects,
      });
    }
  }

  activeGroupId.value = firstGroupIn(MainWindow)?.id ?? [...groups.keys()][0] ?? null;
  if (main.monitor) window.wguiWindow?.restore({ monitor: main.monitor });
  const numbers = live.map(({ name }) => Number(name.split("-").at(-1))).filter(Number.isFinite);
  nextId = Math.max(nextId - 1, ...numbers) + 1;
}

async function applyLayout(opened = []) {
  const live = new Map(state.value.panels.map(({ name, kind, group }) => [name, { name, kind, group: group ?? defaultGroup(kind) }]));
  for (const panel of opened) live.set(panel.name, panel);
  for (const panel of openPanels.values()) {
    if (!live.has(panel.id)) live.set(panel.id, { name: panel.id, kind: panel.kind, group: panel.group });
  }
  const available = [...live.values()].filter(({ kind }) => panels[kind]);
  const placements = new Map();
  const styles = new Map();
  const visibleWindows = layoutWindows(state.value.layout ?? EmptyLayout, available, placements, styles);
  for (const { name, group, kind } of live.values()) {
    if (!panels[kind]) {
      const owner = [...placements.values()].find((winGroups) => winGroups.has(group)) ?? placements.get(MainWindow);
      owner?.set(group, [...(owner.get(group) ?? []), name]);
    }
  }
  const active = new Set([...[...groups.values()].map((group) => group.activePanel), ...state.value.groups.map(({ active: a }) => a)]);
  const activeByGroup = new Map();
  const emptyGeometry = new Map();
  const fixed = new Map((state.value.layout?.windows ?? []).flatMap((w) => (w.rects ?? []).map((record) => [record.group, record])));
  for (const [, winGroups] of placements) {
    for (const [groupName, views] of winGroups) {
      const remembered = views.find((view) => active.has(view));
      if (remembered) activeByGroup.set(groupName, remembered);
      const { tabs = "standard", edge = defaultEdge(tabs), collapsed } = styles.get(groupName) ?? {};
      const { left = 0, top = 0, right = 0, bottom = 0, links = {} } = fixed.get(groupName) ?? {};
      emptyGeometry.set(groupName, { left, top, right, bottom, links, tabs, edge, collapsed: collapsed ?? {} });
    }
  }
  await arrangeTree(placements, activeByGroup, emptyGeometry);
  await renderWindows(visibleWindows, available, active);
}

async function restoreGroups({ windows, panels: savedPanels, groups: savedGroups } = state.value) {
  const live = savedPanels.filter(({ kind }) => panels[kind]);
  const suggested = layoutWindows(state.value.layout ?? EmptyLayout, live);
  const members = new Map();
  for (const { name, kind, group = defaultGroup(kind) } of live) {
    const list = members.get(group) ?? [];
    list.push(name);
    members.set(group, list);
  }
  const restored = [];
  for (const saved of windows) {
    const { name } = saved;
    const preset = suggested.find((w) => w.name === name);
    const { width, height } = dimensions(name, saved);
    const occupied = savedGroups
      .filter((group) => name === group.window && members.has(group.name))
      .map((group) => ({ ...group, id: group.name, views: members.get(group.name) }));
    if (name !== MainWindow && !occupied.length) continue;
    const suggestions = presetBoxes(preset, width, height);
    const rectangles = fillGroupBoxes(occupied, suggestions, width, height);
    restored.push({ name, ...(name !== MainWindow ? { monitor: preset?.monitor } : {}), rectangles, inferLinks: false });
  }
  if (!restored.some(({ name }) => name === MainWindow)) restored.push({ name: MainWindow, rectangles: [], inferLinks: false });
  await renderWindows(restored, live, new Set(savedGroups.map(({ active }) => active)));
}

async function applySelectedLayout() {
  if (arranging || movingDivider() || !ready.value || appliedLayout === layoutSignature.value) return;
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
  const main = state.value.windows.find((w) => w.name === MainWindow);
  const { width: savedWidth } = nativeWindowGeometry(main);
  appliedLayout = layoutSignature.value;
  appliedEdits = state.value.layoutEdits;
  try {
    if (state.value.groups.some(({ left, top, right, bottom }) => right > left && bottom > top)) await restoreGroups();
    else {
      const opened = !savedWidth && !state.value.panels.length ? await openInitialPanels() : [];
      await applyLayout(opened);
    }
  } catch (failure) {
    console.warn("saved layout was not restored", failure);
    groups.clear();
    openPanels.clear();
    mainStage.controller.adopt([]);
  }
  finishArranging(true);
}

async function applyTreeEdits() {
  if (!composed || arranging || !ready.value ||
      appliedLayout !== layoutSignature.value || appliedEdits === state.value.layoutEdits) return;
  if (movingDivider()) return;
  clearTimeout(saveTimer);
  const structureChanged = state.value.layoutStructureEdit > appliedEdits;
  if (!structureChanged || panelGroupsAreOpen()) {
    appliedEdits = state.value.layoutEdits;
    if (structureChanged) {
      closeRemovedPanels();
      showUnplacedPanels();
      for (const saved of state.value.groups) {
        const group = groups.get(saved.name);
        if (group && saved.active && group.panels.includes(saved.active)) group.activePanel = saved.active;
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
    await restoreGroups();
    finishArranging(true);
  } catch (failure) {
    console.warn("workspace edit was not displayed", failure);
    finishArranging();
  }
}

function panelGroupsAreOpen() {
  const { groups: savedGroups, panels: savedPanels } = state.value;
  const destinations = new Map(savedGroups.map(({ name, window }) => [name, window]));
  const desired = new Map(savedPanels.filter(({ kind }) => panels[kind]).map(({ name, group }) => [name, group ?? defaultGroup(kind)]));
  return [...desired.values()].every((groupId) => groups.has(groupId) && groups.get(groupId).window === destinations.get(groupId)) &&
    [...openPanels.values()].every((panel) => !desired.has(panel.id) || desired.get(panel.id) === panel.group);
}

function closeRemovedPanels() {
  const saved = new Set(state.value.panels.map(({ name }) => name));
  closingFromTree = true;
  try {
    for (const panelId of [...openPanels.keys()]) {
      if (!saved.has(panelId)) closePanel(panelId);
    }
  } finally {
    closingFromTree = false;
  }
}

function showUnplacedPanels() {
  for (const { name, kind, group } of state.value.panels) {
    if (!panels[kind] || openPanels.has(name)) continue;
    const key = group ?? defaultGroup(kind);
    const savedGroup = state.value.groups.find((entry) => entry.name === key);
    const windowName = savedGroup?.window ?? MainWindow;
    const number = Number(name.split("-").at(-1));
    if (Number.isFinite(number)) nextId = Math.max(nextId, number + 1);
    placePanelInModel(name, kind, key, windowName);
  }
}

function updateAreas() {
  const savedByName = new Map(state.value.groups.map((group) => [group.name, group]));
  for (const [windowName, stage] of allStages()) {
    const el = stageElementForWindow(windowName);
    if (!el?.clientWidth || !el.clientHeight) continue;
    const activeInWindow = stage.snapshot.value.areas.filter((area) => area.group !== null);
    const rectangles = [];
    for (const area of activeInWindow) {
      const saved = savedByName.get(area.group);
      const box = saved && saved.window === windowName && sideBox(saved, el.clientWidth, el.clientHeight);
      if (box && !rectangles.some((other) => boxesOverlap(box, other))) {
        const model = groups.get(area.group);
        if (model) {
          if (saved.tabs) model.tabs = saved.tabs;
          if (saved.edge) model.edge = saved.edge;
        }
        rectangles.push({ ...saved, ...box, id: area.group });
      }
    }
    if (rectangles.length === activeInWindow.length) {
      stage.controller.adopt(rectangles, {
        size: { width: el.clientWidth, height: el.clientHeight },
        inferLinks: false,
        animateFolds: true,
        view: viewForWindowName(windowName),
      });
    }
  }
}

function finishArranging(save = false) {
  setTimeout(() => {
    const current = appliedLayout === layoutSignature.value && appliedEdits === state.value.layoutEdits;
    if (save && current) showUnplacedPanels();
    arranging = false;
    if (save && current) saveLayout();
    if (appliedLayout !== layoutSignature.value) applySelectedLayout();
    else applyTreeEdits();
    openRequestedWindows();
  }, SaveDelayMs);
}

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
  target.wguiWindow.onState(({ revision, x, y, width, height, state: winState }) => {
    if (trackedWindows.get(name) !== target) return;
    const geometry = { size: [width, height], state: winState };
    if (Number.isFinite(x) && Number.isFinite(y)) geometry.position = [x, y];
    const viewport = stageElementForWindow(name);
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

function dockMembership() {
  const placements = new Map([[MainWindow, new Map()]]);
  if (state.value.layout) layoutWindows(state.value.layout, [], placements);
  const active = new Map();
  const placed = new Set();
  for (const group of groups.values()) {
    if (!group.panels.length) continue;
    for (const winGroups of placements.values()) winGroups.delete(group.id);
    if (!placements.has(group.window)) placements.set(group.window, new Map());
    placements.get(group.window).set(group.id, [...group.panels]);
    active.set(group.id, group.activePanel ?? group.panels[0]);
    for (const panelId of group.panels) placed.add(panelId);
  }
  for (const panel of state.value.panels) {
    if (!placed.has(panel.name) && !panels[panel.kind]) {
      const group = panel.group ?? defaultGroup(panel.kind);
      const winGroups = [...placements.values()].find((entry) => entry.has(group)) ?? placements.get(MainWindow);
      winGroups?.set(group, [...(winGroups.get(group) ?? []), panel.name]);
    }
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
    const { width, height } = dimensions(name, windows.find((w) => w.name === name));
    if (!width || !height) continue;
    const boxes = presetBoxes(preset, width, height).map((box) => ({ ...box, group: box.id, name: box.id }));
    const linked = preset.rects ? updateAreaLinks(boxes, boxes, false) : inferAreaLinks(boxes, { width, height });
    for (const box of linked) {
      const { tabs = "standard", edge = defaultEdge(tabs), collapsed, links } = box;
      expected.set(box.name, { name, ...areaSides(box), scale: { left: width, right: width, top: height, bottom: height }, tabs, edge, collapsed, links });
    }
  }
  const equalFold = (a = {}, b = {}) => a.axis === b.axis && a.letter === b.letter && a.size === b.size &&
    a.trailing === b.trailing && a.before?.tabs === b.before?.tabs && a.before?.edge === b.before?.edge;
  let count = 0;
  for (const [windowName, winGroups] of placements) {
    for (const groupName of winGroups.keys()) {
      const current = geometry.get(groupName);
      if (!current) continue;
      const target = expected.get(groupName);
      if (!target || target.name !== windowName || target.tabs !== current.tabs || target.edge !== current.edge ||
        !equalFold(target.collapsed, current.collapsed) || Object.keys(target.scale).some((side) =>
          Math.abs(current[side] * target.scale[side] - target[side]) > 2 || current.links?.[side] !== target.links?.[side])) ++count;
    }
  }
  return count;
}

function movingDivider() {
  return Boolean(mainStage.snapshot.value.held || [...secondaryWindows.values()].some((w) => w.stage.snapshot.value.held));
}

async function saveLayout(writeBounds = true) {
  if (movingDivider() || appliedEdits !== state.value.layoutEdits) return;
  const signature = layoutSignature.value;
  const geometry = new Map();
  const remember = ({ id, collapsed, ...bounds }) => {
    const group = groups.get(id);
    if (!group) return;
    const { tabs = "standard", edge = defaultEdge(tabs) } = group;
    geometry.set(id, { ...bounds, tabs, edge, collapsed: collapsed ?? {} });
  };
  try {
    const membership = dockMembership();
    const all = allStages();
    for (const [, stage] of all) {
      for (const area of stage.controller.geometry()) remember(area);
    }
    const foldMetrics = all.map(([name, stage]) =>
      stage.controller.measureFoldMetrics(name, groupEls, StripVariable, (el, variable) => cssLength(el, variable)),
    );
    await arrangeTree(
      membership.placements,
      membership.active,
      writeBounds ? geometry : new Map(),
      countLayoutChanges(membership.placements, geometry),
      foldMetrics,
    );
    if (arranging || signature !== layoutSignature.value || appliedEdits !== state.value.layoutEdits) return;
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

const viewSignature = computed(() => {
  const { panelViews, floatingViews: overlays = [], windows, panelBars: bars = {}, groups: savedGroups = [], windowBar } = state.value;
  if (!panelViews) return null;
  const widgets = [
    ...windows.flatMap(({ titleBar }) => collectBarWidgets(titleBar)),
    ...Object.values(bars).flatMap((bar) => collectBarWidgets(bar)),
    ...savedGroups.flatMap(({ titleBar }) => collectBarWidgets(titleBar)),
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
  [() => state.value.connected, panelsLoaded, localeLoaded],
  ([connected, loaded, localized]) => {
    if (!connected || !loaded || !localized || composed) return;
    composed = true;
    ready.value = true;
    restoreMainWindow(state.value.windows.find((candidate) => candidate.name === MainWindow)).then(async () => {
      await arrange();
      if (mainStageEl.value) {
        stageObserver = new ResizeObserver(() => mainStage.resize());
        stageObserver.observe(mainStageEl.value);
      }
      trackWindow(MainWindow, window);
      watchEffect(() => {
        for (const [name, win] of secondaryWindows) {
          win.view.document.body.classList.toggle("layered", gaps.has(name));
          win.view.document.body.classList.toggle("dragging", dragging.value);
          const mode = popoutChrome.value.get(name)?.className;
          win.view.document.body.classList.toggle("window-without-header", mode === "window-without-header");
          win.view.document.body.classList.toggle("window-with-compact-header", mode === "window-with-compact-header");
        }
      });
      window.wguiWindow?.show();
    });
  },
  { immediate: true },
);

function canDetach(panelId) {
  const panel = openPanels.get(panelId);
  const group = panel ? groups.get(panel.group) : null;
  if (!group) return false;
  if (group.window === MainWindow) return true;
  return [...openPanels.values()].some((other) => other.id !== panelId && groups.get(other.group)?.window === group.window);
}

async function popOut(panelId) {
  if (!canDetach(panelId)) return;
  const panel = openPanels.get(panelId);
  const sourceGroup = panel ? groups.get(panel.group) : null;
  if (!panel || !sourceGroup) return;
  const sourceEl = groupEls.get(sourceGroup.id);
  const target = viewForWindowName(sourceGroup.window) ?? window;
  const bounds = sourceEl?.getBoundingClientRect() ?? { left: 100, top: 100, width: 640, height: 480 };
  const zoom = getZoomFactor();
  const winName = `popout-${crypto.randomUUID().slice(0, 8)}`;
  const newGroupId = allocateGroupName();
  const geometry = {
    x: target.screenX + Math.round(bounds.left * zoom),
    y: target.screenY + Math.round(bounds.top * zoom),
    width: Math.max(Math.round(bounds.width * zoom), MinimumWindowWidth),
    height: Math.max(Math.round(bounds.height * zoom), MinimumWindowHeight),
  };
  placePanelInModel(panel.id, panel.kind, newGroupId, winName);
  await openSecondaryWindow(winName, {
    geometry,
    rectangles: [{ id: newGroupId, x: 0, y: 0, w: geometry.width, h: geometry.height }],
    inferLinks: true,
  });
  scheduleSave({ immediate: true });
}

function resolveTabContext(panelId, groupId) {
  const group = groups.get(groupId);
  const panel = openPanels.get(panelId);
  if (!group || !panel) return null;
  const currentCollapsed = isGroupCollapsed(groupId);
  const others = group.panels.filter((id) => id !== panelId);
  const styleOptions = ["standard", "segments", "title", "icons"].map((value) => ({ value, label: t(`tabs.kind.${value}`) }));
  const edgeOptions = ["top", "bottom", "left", "right"].map((value) => ({ value, label: t(`tabs.edge.${value}`) }));
  return {
    windowName: group.window,
    groupName: groupId,
    panelName: panelId,
    panelKind: panel.kind,
    commands: {
      popout: { disabled: !canDetach(panelId), run: () => popOut(panelId) },
      close: { run: () => closePanel(panelId) },
      close_others: { disabled: !others.length, run: () => others.forEach((other) => closePanel(other)) },
      tabs_style: {
        hidden: currentCollapsed,
        value: group.tabs,
        choices: styleOptions,
        run: (tabs) => applyTabs(group, tabs, group.edge),
      },
      tabs_edge: {
        hidden: currentCollapsed,
        value: group.edge,
        choices: edgeOptions,
        run: (edge) => applyTabs(group, group.tabs, edge),
      },
    },
  };
}
provide("resolveTabContext", resolveTabContext);

function applyTabs(group, tabs, edge) {
  group.tabs = tabs;
  group.edge = edge;
  scheduleSave();
}

const EdgeMargin = 2;
let activeDrag = null; // { panelId, groupId }
let outside = false;
let dropped = false;
let nearEdge = false;

function startTabDrag(payload) {
  activeDrag = payload;
  dragging.value = true;
  outside = dropped = nearEdge = false;
}

function handleDrop({ stage, targetGroupId, targetPanelId, after, emptyId, zone }) {
  dropped = true;
  const payload = activeDrag;
  activeDrag = null;
  stopDragging();
  if (!payload) return;
  const panel = openPanels.get(payload.panelId);
  if (!panel) return;
  const sourceGroup = groups.get(panel.group);
  if (!sourceGroup) return;
  const targetWindowName = targetGroupId
    ? groups.get(targetGroupId)?.window
    : (stage === mainStage.controller ? MainWindow : [...secondaryWindows].find(([, w]) => w.stage.controller === stage)?.[0]);
  if (!targetWindowName) return;

  if (zone === "tab" && targetGroupId) {
    const dest = groups.get(targetGroupId);
    if (!dest) return;
    if (dest.id === sourceGroup.id) {
      const fromIndex = dest.panels.indexOf(panel.id);
      if (fromIndex < 0) return;
      let toIndex = targetPanelId ? dest.panels.indexOf(targetPanelId) + (after ? 1 : 0) : dest.panels.length;
      if (toIndex > fromIndex) toIndex -= 1;
      dest.panels.splice(fromIndex, 1);
      dest.panels.splice(Math.max(0, toIndex), 0, panel.id);
      dest.activePanel = panel.id;
      scheduleSave();
      return;
    }
    const targetIdx = targetPanelId ? dest.panels.indexOf(targetPanelId) + (after ? 1 : 0) : dest.panels.length;
    placePanelInModel(panel.id, panel.kind, targetGroupId, targetWindowName, { insertAt: Math.max(0, targetIdx) });
    scheduleSave();
    return;
  }

  if (zone === "center" && targetGroupId) {
    if (panel.group === targetGroupId) return;
    placePanelInModel(panel.id, panel.kind, targetGroupId, targetWindowName);
    scheduleSave();
    return;
  }

  if (zone === "empty" && emptyId) {
    if (sourceGroup.panels.length === 1 && sourceGroup.window === targetWindowName) {
      stage.placeInEmpty(emptyId, sourceGroup.id);
      activeGroupId.value = sourceGroup.id;
      return;
    }
    const newGroupId = allocateGroupName();
    placePanelInModel(panel.id, panel.kind, newGroupId, targetWindowName);
    stage.placeInEmpty(emptyId, newGroupId);
    return;
  }

  if (targetGroupId && (zone === "left" || zone === "right" || zone === "top" || zone === "bottom")) {
    if (sourceGroup.id === targetGroupId && sourceGroup.panels.length === 1) {
      stage.shiftToHalf(targetGroupId, zone, viewForWindowName(targetWindowName));
      return;
    }
    if (sourceGroup.panels.length === 1 && sourceGroup.window === targetWindowName) {
      stage.splitGroup(targetGroupId, zone, sourceGroup.id);
      activeGroupId.value = sourceGroup.id;
      return;
    }
    const newGroupId = allocateGroupName();
    placePanelInModel(panel.id, panel.kind, newGroupId, targetWindowName);
    stage.splitGroup(targetGroupId, zone, newGroupId, true);
  }
}

const windowOf = (event) => event.target?.ownerDocument?.defaultView ?? window;
const heightOf = (view) => view.document.documentElement.clientHeight;

function startDrag() {
  dragging.value = true;
  outside = dropped = nearEdge = false;
}

function trackPosition(event) {
  const view = windowOf(event);
  const { clientX: x, clientY: y } = event;
  nearEdge = x < EdgeMargin || y < EdgeMargin || x > view.innerWidth - EdgeMargin || y > heightOf(view) - EdgeMargin;
  outside = false;
}

function stopDragging() {
  dragging.value = false;
  mainStage.controller.setHovered(null);
  for (const win of secondaryWindows.values()) win.stage.controller.setHovered(null);
}

function endDrag(event) {
  stopDragging();
  const view = windowOf(event);
  const beyond = event.clientX < 0 || event.clientY < 0 || event.clientX > view.innerWidth || event.clientY > heightOf(view);
  const released = !dropped && (outside || nearEdge || beyond);
  const detachedId = released && activeDrag?.panelId ? activeDrag.panelId : null;
  activeDrag = null;
  if (detachedId) void popOut(detachedId);
}

const leaveWindow = (event) => {
  if (!event.relatedTarget) outside = true;
};
const markDropped = () => {
  dropped = true;
  setTimeout(stopDragging);
};
const clearStaleDrag = () => dragging.value && stopDragging();

const DirectionOfVerb = {
  focus_left: "left",
  focus_right: "right",
  focus_up: "up",
  focus_down: "down",
};

let focusSeq = 0;
let lastHistoryStack = null;
let historySelectCache = null; // { nodeId, actionId } | null
const targetRecency = new Map();
const recordTargetFocus = (id) => {
  if (id) targetRecency.set(id, ++focusSeq);
};
watch(() => state.value.connected, (connected) => {
  if (!connected) {
    lastHistoryStack = null;
    historySelectCache = null;
  }
});
function resolveHistoryNode() {
  return state.value.nodes?.find((n) => n.depth === 1 && !n.retiring && (n.type === "History" || n.name === "History")) ?? null;
}
function syncHistoryStack(target) {
  if (!state.value.connected) return;
  const stack = resolveHistoryStack(target, panels);
  if (!stack || stack === lastHistoryStack) return;
  lastHistoryStack = stack;
  const historyNode = resolveHistoryNode();
  if (!historyNode) {
    historySelectCache = null;
    return;
  }
  if (historySelectCache?.nodeId === historyNode.id && historySelectCache.actionId !== undefined) {
    client.sdk.invoke(historySelectCache.actionId, [stack]).catch(() => {
      historySelectCache = null;
    });
    return;
  }
  client.sdk.node(historyNode.id)
    .then(({ exports }) => {
      const action = exports.find((entry) => entry.kind === "action" && entry.name === "select");
      if (!action) return;
      historySelectCache = { nodeId: historyNode.id, actionId: action.id };
      if (state.value.connected && lastHistoryStack === stack) {
        return client.sdk.invoke(action.id, [stack]);
      }
    })
    .catch(() => {});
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
    const groupEl = target?.closest?.(".area-group") ?? null;
    const inHeader = Boolean(target?.closest?.(".area-group-header"));
    const isScene = Boolean(target?.matches?.(".background-layer .scene"));
    const groupId = groupEl?.dataset?.groupId;
    if (groupId && groups.has(groupId)) {
      recordTargetFocus(`${groupId}:${inHeader ? "header" : "content"}`);
      activeGroupId.value = groupId;
    } else if (isScene) {
      recordTargetFocus("scene");
    }
  };
  const enterGroupContent = async (groupId) => {
    if (!groups.has(groupId)) return;
    if (isGroupCollapsed(groupId)) await toggleGroupFold(groupId, false);
    await nextTick();
    focusPanelElement(findActivePanelElement(view.document, groupEls.get(groupId)));
  };
  const onKeydown = async (event) => {
    const target = event.target;
    if (event.altKey || event.ctrlKey || event.metaKey || isContextMenuOpen(view)) return;
    const groupEl = target?.closest?.(".area-group");
    const groupId = groupEl?.dataset?.groupId;
    const group = groupId ? groups.get(groupId) : null;
    if (!groupEl || !group) return;

    if (target.closest(".area-group-header")) {
      const action = headerNavigationAction(headerEdgeOf(groupEl), event.key);
      if (action) {
        event.preventDefault();
        event.stopPropagation();
        if (action === "enter") {
          const tab = target.closest(".panel-tab");
          const panelId = tab?.dataset?.panelId;
          if (panelId && group.panels.includes(panelId) && group.activePanel !== panelId) selectPanel(group.id, panelId);
          await enterGroupContent(group.id);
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
      const panelId = tab?.dataset?.panelId;
      if (!panelId || !group.panels.includes(panelId)) return;
      if (event.key === "Enter") {
        event.preventDefault();
        event.stopPropagation();
        if (group.activePanel !== panelId) selectPanel(group.id, panelId);
        await enterGroupContent(group.id);
      } else if (event.key === " ") {
        event.preventDefault();
        event.stopPropagation();
        const wasSelected = group.activePanel === panelId;
        const collapsed = isGroupCollapsed(group.id);
        if (!wasSelected) {
          selectPanel(group.id, panelId);
          if (collapsed) await toggleGroupFold(group.id, false);
        } else {
          await toggleGroupFold(group.id, true);
        }
        nextTick(() => focusGroupHeader(groupEls.get(group.id), group.activePanel));
      } else if (event.key === "Delete" || event.key === "Backspace") {
        event.preventDefault();
        event.stopPropagation();
        closePanel(panelId);
        nextTick(() => focusGroupHeader(groupEls.get(group.id), group.activePanel));
      }
      return;
    }

    if (target.closest(".wgui-panel") && event.key === "Escape" && !event.defaultPrevented && !isEditableElement(target)) {
      if (focusGroupHeader(groupEls.get(group.id), group.activePanel)) {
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
  const windowName = nameOfWindow(view);
  const stage = windowName ? stageForWindowName(windowName) : null;
  if (!stage) return [];
  const targets = [];
  for (const area of stage.snapshot.value.areas) {
    if (!area.group) continue;
    const group = groups.get(area.group);
    const groupEl = groupEls.get(area.group);
    if (!group || !groupEl || !group.panels.length) continue;
    const collapsed = Boolean(area.collapsed);
    if (includeHeaders) {
      const headerRect = groupEl.querySelector?.(".area-group-header")?.getBoundingClientRect();
      if (headerRect && headerRect.width > 1 && headerRect.height > 1) {
        targets.push({ id: `${group.id}:header`, kind: "header", group, groupEl, rect: headerRect });
      }
      if (!collapsed) {
        const contentRect = groupEl.querySelector?.(".area-group-content")?.getBoundingClientRect();
        if (contentRect && contentRect.width > 1 && contentRect.height > 1) {
          targets.push({ id: `${group.id}:content`, kind: "group", group, groupEl, rect: contentRect });
        }
      }
    } else {
      const rect = groupEl.getBoundingClientRect();
      if (rect && rect.width > 1 && rect.height > 1) {
        targets.push({ id: group.id, kind: collapsed ? "header" : "group", group, groupEl, rect });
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
  const groupEl = active?.closest?.(".area-group");
  if (groupEl) {
    if (includeHeaders) {
      const inHeader = Boolean(active.closest(".area-group-header"));
      const preferred = targets.find((target) => target.groupEl === groupEl && target.kind === (inHeader ? "header" : "group"));
      const fallback = preferred ?? targets.find((target) => target.groupEl === groupEl);
      if (fallback) return fallback.id;
    } else {
      const matched = targets.find((target) => target.groupEl === groupEl);
      if (matched) return matched.id;
    }
  }
  const fallback = activeGroupId.value;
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
  if (!ready.value) return false;
  const windowName = nameOfWindow(view) ?? MainWindow;
  const activeInView = () => {
    const current = groups.get(activeGroupId.value);
    if (current && current.window === windowName) return current;
    return firstGroupIn(windowName);
  };
  if (verb === "focus_search") {
    const groupEl = view.document.activeElement?.closest?.(".area-group") ?? groupEls.get(activeInView()?.id);
    triggerPanelSearch(findActivePanelElement(view.document, groupEl));
    return true;
  }
  if (verb === "next_tab" || verb === "prev_tab") {
    const groupEl = view.document.activeElement?.closest?.(".area-group");
    const group = (groupEl?.dataset?.groupId && groups.get(groupEl.dataset.groupId)) ?? activeInView();
    if (!group || group.panels.length < 2) return true;
    const inHeader = Boolean(view.document.activeElement?.closest?.(".area-group-header"));
    const step = verb === "next_tab" ? 1 : -1;
    const index = group.panels.indexOf(group.activePanel);
    const next = group.panels[(Math.max(0, index) + step + group.panels.length) % group.panels.length];
    selectPanel(group.id, next);
    nextTick(() =>
      inHeader
        ? focusGroupHeader(groupEls.get(group.id), group.activePanel)
        : focusPanelElement(findActivePanelElement(view.document, groupEls.get(group.id))),
    );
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
    const headerGroupEl = active?.closest?.(".area-group-header")?.closest?.(".area-group");
    const headerGroupId = headerGroupEl?.dataset?.groupId;
    const headerGroup = headerGroupId ? groups.get(headerGroupId) : null;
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
      } else if (action === "enter" && !isGroupCollapsed(headerGroup.id)) {
        focusPanelElement(findActivePanelElement(view.document, headerGroupEl));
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
    const focused = source?.groupEl?.contains(active) && active.getBoundingClientRect();
    focusWindowHeader(target, focused?.width ? focused : source?.rect);
    return true;
  }
  if (target.kind === "scene") {
    target.element.focus({ preventScroll: true });
    return true;
  }
  activeGroupId.value = target.group.id;
  if (target.kind === "header") {
    nextTick(() => focusGroupHeader(target.groupEl, target.group.activePanel));
    return true;
  }
  nextTick(() => focusPanelElement(findActivePanelElement(view.document, target.groupEl)));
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

function watchDrags(target) {
  Object.entries(listeners).forEach(([name, listener]) => target.addEventListener(name, listener, true));
  return () => Object.entries(listeners).forEach(([name, listener]) => target.removeEventListener(name, listener, true));
}

async function handleScreenshotRequest(message) {
  try {
    const windows = [{ name: MainWindow, width: window.innerWidth, height: window.innerHeight }];
    for (const [name, entry] of secondaryWindows) {
      if (!entry.view.closed) windows.push({ name, width: entry.view.innerWidth, height: entry.view.innerHeight });
    }
    const open = [];
    for (const panel of openPanels.values()) {
      const group = groups.get(panel.group);
      if (!group) continue;
      const active = group.activePanel === panel.id;
      const collapsed = isGroupCollapsed(group.id);
      let rect = null;
      if (active && !collapsed) {
        const groupEl = groupEls.get(group.id);
        const panelEl = groupEl?.querySelector?.(`.wgui-panel[data-wgui-panel-id="${CSS.escape(panel.id)}"]`);
        const contentRect = panelEl?.getBoundingClientRect?.();
        const groupRect = groupEl?.getBoundingClientRect?.();
        if (contentRect && contentRect.width > 0 && contentRect.height > 0 && groupRect && groupRect.width > 0 && groupRect.height > 0) {
          rect = { x: groupRect.left, y: groupRect.top, width: groupRect.width, height: groupRect.height };
        }
      }
      open.push({ id: panel.id, kind: panel.kind, window: group.window, active, collapsed, rect });
    }

    const resolved = resolveScreenshotTarget({ target: message.target ?? "", windows, panels: open, mainWindow: MainWindow });
    const winMeta = windows.find((entry) => entry.name === resolved.window);
    const captureRect = resolveCaptureRect(resolved.rect, message.rect ?? null, winMeta);
    const targetWindow = trackedWindows.get(resolved.window) ?? (resolved.window === MainWindow ? window : secondaryWindows.get(resolved.window)?.view);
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
      ready: ready.value && panelsLoaded.value && state.value.connected,
    },
  };
}

const followCtrl = (event) => mainStage.controller.setTearing(event.ctrlKey);
const releaseCtrl = () => mainStage.controller.setTearing(false);
const markUnloading = () => (unloading = true);
let stopMainDrags = null;

onMounted(() => {
  setPanelRevealer(reveal);
  watchInput(window);
  stopWindowCommands = client.onWindowCommand((windowName, command) => {
    const target = trackedWindows.get(windowName) ?? (windowName === MainWindow ? window : secondaryWindows.get(windowName)?.view);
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
  stopMainDrags = watchDrags(document);
});

onUnmounted(() => {
  setPanelRevealer(null);
  stopContextMenu?.();
  stopWindowFocus?.();
  stopWebKeybinds?.();
  stopSyncBinds?.();
  stopWindowCommands?.();
  stopScreenshots?.();
  stopMainDrags?.();
  mainStage.stop();
  for (const name of [...secondaryWindows.keys()]) closeSecondaryWindow(name);
  closeContextMenu();
  window.removeEventListener("keydown", followCtrl, true);
  window.removeEventListener("keyup", followCtrl, true);
  window.removeEventListener("blur", releaseCtrl);
  window.removeEventListener("beforeunload", markUnloading, true);
  stageObserver?.disconnect();
});
</script>

<template>
  <main class="workspace" :class="[mainChrome.className, { layered: gaps.has(MainWindow), dragging }]">
    <div ref="parkingEl" hidden aria-hidden="true" />
    <WindowFrame
      :target="mainWindow"
      :name="MainWindow"
      :title-bar="mainChrome.titleBar"
      :controls-in-tabs="Boolean(mainChrome.tabGroup)"
      :fallback-controls="Boolean(mainChrome.fallbackControls)"
      :ready="ready && panelsLoaded"
      :show-underlay="gaps.has(MainWindow)"
      :connection="connection"
    />
    <WorkspaceStage
      ref="mainStageComponent"
      :stage="mainStage.controller"
      :snapshot="mainStage.snapshot.value"
      :groups="groups"
      :panels-map="openPanels"
      :active-group-id="activeGroupId"
      :window-controls="tabWindowControls"
      :get-group-zones="groupZoneItems"
      :get-header-context="groupHeaderContext"
      :get-preview-fold="(id) => previewFolds.get(id)"
      :on-host="registerGroupHost"
      :on-group-el="registerGroupEl"
      :on-select-group="selectGroup"
      :on-select-panel="selectPanel"
      :on-toggle-group="toggleGroupFold"
      :on-close-panel="closePanel"
      :on-start-drag="startTabDrag"
      :on-drop-panel="handleDrop"
    />

    <Teleport v-for="panel in openPanelList" :key="panel.id" :to="groupHosts.get(panel.group) ?? parkingEl">
      <div
        v-show="groups.get(panel.group)?.activePanel === panel.id"
        tabindex="-1"
        class="wgui-panel"
        :data-active="groups.get(panel.group)?.activePanel === panel.id ? 'true' : 'false'"
        :data-wgui-package="panels[panel.kind].packageName"
        :data-wgui-panel="panel.kind"
        :data-wgui-panel-id="panel.id"
      >
        <component :is="panels[panel.kind].view" :panel="panel.id" />
      </div>
    </Teleport>

    <Teleport v-for="[name, win] in secondaryWindows" :key="name" :to="win.view.document.body">
      <WindowFrame
        :target="win.view"
        :name="name"
        :title-bar="popoutChrome.get(name)?.titleBar"
        :controls-in-tabs="Boolean(popoutChrome.get(name)?.tabGroup)"
        :fallback-controls="Boolean(popoutChrome.get(name)?.fallbackControls)"
        ready
        :show-underlay="gaps.has(name) && !isEmptyRequestedWindow(name)"
        :connection="connection"
      />
      <WorkspaceStage
        :ref="(el) => (win.stageEl = el)"
        :stage="win.stage.controller"
        :snapshot="win.stage.snapshot.value"
        :groups="groups"
        :panels-map="openPanels"
        :active-group-id="activeGroupId"
        :window-controls="tabWindowControls"
        :empty-button-text="isEmptyRequestedWindow(name) ? t('window.open_panel') : ''"
        :empty-button-disabled="!state.connected || !win.stage.controller.freePlace() || !Object.keys(panels).length"
        :get-group-zones="groupZoneItems"
        :get-header-context="groupHeaderContext"
        :get-preview-fold="(id) => previewFolds.get(id)"
        :on-host="registerGroupHost"
        :on-group-el="registerGroupEl"
        :on-select-group="selectGroup"
        :on-select-panel="selectPanel"
        :on-toggle-group="toggleGroupFold"
        :on-close-panel="closePanel"
        :on-start-drag="startTabDrag"
        :on-drop-panel="handleDrop"
        :on-empty-action="(e) => pickWindowPanel(e, name)"
      />
    </Teleport>

    <component
      v-for="(floating, kind) in floatingViews"
      :key="kind"
      :is="floating.view"
      :package-name="floating.packageName"
      :ready="ready && panelsLoaded && state.connected"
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
