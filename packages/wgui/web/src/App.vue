<script setup>
import { computed, onMounted, onUnmounted, ref, watch } from "vue";
import { DockviewVue, getPanelData, themeAbyss } from "dockview-vue";
import { panels, PanelMinimum } from "./panels/registry.js";
import WindowControls from "./WindowControls.vue";
import PanelTab from "./PanelTab.vue";
import { client } from "./client.js";
import { createCollapse } from "./collapse.js";
import { decodeGrid, decodeWindow, encodeGrid, encodeWindow, HoleId } from "./gridText.js";
import { useClient } from "./useClient.js";

// Colors live in style.css as overrides of this theme's variables, so they follow a panel into its own window.
const theme = { ...themeAbyss, name: "lattice", dndOverlayBorder: "2px solid var(--accent)", dndTabIndicator: "line" };

const state = useClient();
const api = ref(null);
const background = ref(null);
const dragging = ref(false);
const mainWindow = window;
const MinimumWindowWidth = 420;
const MinimumWindowHeight = 320;
const Unplaced = -1e9;
let nextId = 1;
let composed = false;
let arranging = false;
let tabStyles = {};
const popoutNames = new Map();
const savedPopouts = new Map();
const MainWindow = "main";
const FloatingBorder = 2;
let saveTimer = 0;
const SaveDelayMs = 400;
const ResizeWaitMs = 500;

const connection = computed(() => {
  if (state.value.error) return { online: false, text: state.value.error };
  if (!state.value.connected) return { online: false, text: "Нет связи" };
  return { online: true, text: `Runtime · ${state.value.nodes.length}` };
});

// A panel is a node of the runtime tree; the view opens at once and leaves if the node is refused.
function open(component, position) {
  const name = `${component}-${nextId++}`;
  const panel = api.value.addPanel({
    id: name,
    title: panels[component].title,
    component,
    minimumWidth: PanelMinimum.width,
    minimumHeight: PanelMinimum.height,
    ...(position ? { position } : {}),
  });
  client.request("addPanel", { name, kind: component }).catch((failure) => {
    console.warn("panel was not created", failure.message);
    panel.api.close();
  });
  return panel;
}

const collapse = createCollapse({ dock: () => api.value, styles: () => tabStyles, restyle: styleTabs });

function styleTabs(group, tabs, side) {
  group.element.classList.remove(`tabs-${tabStyles[group.id]?.tabs}`);
  tabStyles[group.id] = { tabs, side };
  group.element.classList.add(`tabs-${tabs}`);
  group.element.classList.toggle("tabs-at-right", side === "right");
  group.api.setHeaderPosition(tabs === "rail" ? (side === "right" ? "right" : "left") : "top");
  if (tabs === "none") group.header.hidden = true;
}

// The transparent place of the grid where the background shows: it can be split, but takes no tabs.
function addBackgroundHole() {
  dressHole(api.value.addPanel({ id: HoleId, title: "", component: "hole" }).group);
}

function dressHole(group) {
  group.element.classList.add("background-hole");
  group.header.hidden = true;
  group.locked = true;
}

function composeGroup(description, placed) {
  const { id, side, beside, size, tabs = "standard", panels: names = [] } = description;
  const known = names.filter((name) => panels[name]);
  if (!known.length) return null;
  const first = open(known[0], side ? { direction: side, ...(placed[beside] ? { referenceGroup: placed[beside] } : {}) } : undefined);
  for (const name of known.slice(1)) open(name, { referenceGroup: first.group });
  if (id) placed[id] = first.group;
  styleTabs(first.group, tabs, side);
  // The size is applied once every neighbour exists: the grid redistributes space on each split.
  return size ? () => first.api.setSize(side === "above" || side === "below" ? { height: size } : { width: size }) : null;
}

function compose(composition) {
  background.value = panels[composition.background] ? composition.background : null;
  if (background.value) addBackgroundHole();
  const placed = {};
  const resizes = (composition.group ?? []).map((group) => composeGroup(group, placed));
  resizes.forEach((resize) => resize?.());
}

function kindOf(name) {
  return state.value.panels.find((panel) => panel.name === name)?.kind ?? name.replace(/-\d+$/, "");
}

function panelStates(names) {
  const entries = names.map((name) => {
    if (name === HoleId) return [name, { id: name, contentComponent: "hole", title: "" }];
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
  const decoded = decodeWindow(window.grid, context);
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
  background.value = panels[main.background] ? main.background : null;
  const context = { next: 0, styles: {} };
  const decoded = decodeGrid(main.grid, context);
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
    styleTabs(group, style.tabs, style.side);
    collapse.adopt(group, style.collapsed);
  }
  const hole = api.value.panels.find((panel) => panel.id === HoleId);
  if (hole) dressHole(hole.group);
  const alive = new Set(state.value.panels.map((panel) => panel.name));
  for (const panel of [...api.value.panels]) if (panel.id !== HoleId && !alive.has(panel.id)) panel.api.close();
  const shown = new Set(api.value.panels.map((panel) => panel.id));
  for (const name of alive) if (!shown.has(name)) client.request("removePanel", { name }).catch(() => {});
  const numbers = api.value.panels.map((panel) => Number(panel.id.split("-").at(-1))).filter(Number.isFinite);
  nextId = Math.max(0, ...numbers) + 1;
}

function arrange() {
  arranging = true;
  const { composition, windows } = state.value;
  const main = windows.find((window) => window.name === MainWindow);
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

function saveLayout() {
  collapse.expandMoved(api.value.toJSON().grid);
  const layout = api.value.toJSON();
  setWindow(MainWindow, {
    grid: encodeGrid(layout.grid, tabStyles),
    background: background.value ?? "",
    floating: (layout.floatingGroups ?? []).map(encodeFloating),
  });
  const written = new Set([MainWindow]);
  for (const entry of layout.popoutGroups ?? []) {
    const name = popoutNames.get(firstGroupId(entry));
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
  setWindow(MainWindow, { grid: "", background: "", floating: [] });
  api.value.clear();
  tabStyles = {};
  compose(state.value.composition);
  finishArranging();
}

watch(
  [api, () => state.value.composition],
  ([ready, composition]) => {
    if (!ready || !composition || composed) return;
    composed = true;
    // The zones along the window border would take a tab that its own strip does not accept.
    ready.onWillShowOverlay((event) => {
      if (event.kind === "edge" && overTabStrip(event.nativeEvent)) event.preventDefault();
    });
    ready.onDidAddPopoutGroup(({ group, window: opened }) => {
      // The name outlives the run, unlike the group id: it is what the saved position is found by.
      const saved = savedPopouts.get(group.panels[0]?.id);
      const name = saved?.name ?? `popout-${crypto.randomUUID().slice(0, 8)}`;
      popoutNames.set(group.id, name);
      opened.wguiWindow?.setName(name);
      if (saved) opened.wguiWindow?.restore({ state: saved.state });
      watchDrags(opened.document);
      trackWindow(name, opened);
    });
    restoreMainWindow(state.value.windows.find((candidate) => candidate.name === MainWindow)).then(() => {
      arrange();
      ready.onDidLayoutChange(scheduleSave);
      ready.onDidRemovePanel((panel) => {
        if (!arranging && panel.id !== HoleId) client.request("removePanel", { name: panel.id }).catch(() => {});
      });
      trackWindow(MainWindow, window);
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
  const position = {
    left: window.screenX + bounds.left,
    top: window.screenY + bounds.top,
    width: Math.max(bounds.width, MinimumWindowWidth),
    height: Math.max(bounds.height, MinimumWindowHeight),
  };
  api.value.addPopoutGroup(item, { popoutUrl, position });
}

// Closing a window returns its panels to where they were in the grid.
function returnToGrid(group) {
  group.api.location.getWindow().close();
}

// A window-wide drop target wide enough to hit, not the library's 10 pixels.
const rootDropZone = { activationSize: { type: "pixels", value: 28 }, size: { type: "percentage", value: 25 } };

const tabMenu = () => ["float", "popout", "maximize", "separator", "close", "closeOthers"];

// The empty center passes the pointer to the background, except while a panel is dragged there.
// Dockview has no gesture for leaving the window: a tab released outside it becomes a window.
// Wayland may not report the pointer leaving, so the last position at the very border counts too.
const EdgeMargin = 2;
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

function trackPosition(event) {
  const view = windowOf(event);
  const { clientX: x, clientY: y } = event;
  nearEdge = x < EdgeMargin || y < EdgeMargin || x > view.innerWidth - EdgeMargin || y > view.innerHeight - EdgeMargin;
  outside = false;
}

function endDrag(event) {
  dragging.value = false;
  const view = windowOf(event);
  const beyond = event.clientX < 0 || event.clientY < 0 || event.clientX > view.innerWidth || event.clientY > view.innerHeight;
  const released = !dropped && (outside || nearEdge || beyond);
  const panel = released && draggedPanel ? api.value.panels.find((candidate) => candidate.id === draggedPanel) : null;
  draggedPanel = null;
  const aloneInWindow = panel?.group.api.location.type === "popout" && panel.group.size === 1;
  if (panel && !aloneInWindow) popOut(panel);
}

const leaveWindow = (event) => {
  if (!event.relatedTarget) outside = true;
};
const markDropped = () => (dropped = true);

const listeners = { dragstart: startDrag, dragover: trackPosition, dragleave: leaveWindow, drop: markDropped, dragend: endDrag };
let unwatchSashes = null;
onMounted(() => {
  watchDrags(document);
  unwatchSashes = collapse.watchSashes(document);
});
onUnmounted(() => {
  unwatchDrags(document);
  unwatchSashes?.();
});
</script>

<template>
  <main class="workspace" :class="{ layered: background, dragging }">
    <header class="titlebar">
      <div class="brand">Lattice<span>Lab</span></div>
      <nav class="menu">
        <button v-for="(panel, name) in panels" :key="name" :disabled="!api" @click="open(name)">{{ panel.title }}</button>
      </nav>
      <nav class="menu"><button :disabled="!api" title="Вернуть раскладку из composition.toml" @click="resetLayout">Сбросить</button></nav>
      <div class="drag-space" />
      <span class="connection" :class="connection.online ? 'online' : 'offline'">{{ connection.text }}</span>
      <WindowControls :target="mainWindow" />
    </header>
    <section class="stage">
      <div v-if="background" class="background-layer"><component :is="panels[background].view" /></div>
      <DockviewVue class="dock" :theme="theme" dnd-strategy="html5" :dnd-edges="rootDropZone" :popout-url="popoutUrl" :get-tab-context-menu-items="tabMenu" @ready="api = $event.api">
        <template v-for="(panel, kind) in panels" #[`panel-${kind}`]><component :is="panel.view" /></template>
        <template #panel-hole><div /></template>
        <template #watermark><span /></template>
        <template #defaultTab="{ api: tab }">
          <PanelTab :api="tab" :icon="panels[tab.component]?.icon" @toggle="collapse.toggle(tab.group, $event)" />
        </template>
        <template #rightHeaderActions="{ group }">
          <div v-if="group.api.location.type === 'popout'" class="popout-actions">
            <button class="header-action" title="Вернуть в раскладку" aria-label="Вернуть в раскладку" @click="returnToGrid(group)">⤓</button>
            <WindowControls :target="group.api.location.getWindow()" />
          </div>
          <button
            v-if="group.api.location.type !== 'popout'"
            class="header-action"
            title="В отдельное окно"
            aria-label="Открыть группу в отдельном окне"
            @click="popOut(group)"
          >
            ⧉
          </button>
        </template>
      </DockviewVue>
    </section>
  </main>
</template>
