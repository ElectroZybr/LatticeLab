<script setup>
import { computed, onMounted, onUnmounted, ref, watch } from "vue";
import { DockviewVue, getPanelData, themeAbyss } from "dockview-vue";
import TreePanel from "./panels/TreePanel.vue";
import InspectorPanel from "./panels/InspectorPanel.vue";
import ScenePanel from "./panels/ScenePanel.vue";
import WindowControls from "./WindowControls.vue";
import { client } from "./client.js";
import { useClient } from "./useClient.js";

// Colors live in style.css as overrides of this theme's variables, so they follow a panel into its own window.
const theme = { ...themeAbyss, name: "lattice", dndOverlayBorder: "2px solid var(--accent)" };
const panels = { tree: { title: "Дерево", view: TreePanel }, inspector: { title: "Инспектор", view: InspectorPanel }, scene: { title: "Сцена", view: ScenePanel } };

const state = useClient();
const api = ref(null);
const background = ref(null);
const dragging = ref(false);
const mainWindow = window;
const MinimumWindowWidth = 420;
const MinimumWindowHeight = 320;
let nextId = 1;
let composed = false;
let arranging = false;
let tabStyles = {};
let saveTimer = 0;
const HoleId = "background-hole";
const LayoutVersion = 1;
const SaveDelayMs = 400;

const connection = computed(() => {
  if (state.value.error) return { online: false, text: state.value.error };
  if (!state.value.connected) return { online: false, text: "Нет связи" };
  return { online: true, text: `Runtime · ${state.value.nodes.length}` };
});

function open(component, position) {
  return api.value.addPanel({
    id: `${component}-${nextId++}`,
    title: panels[component].title,
    component,
    minimumWidth: 160,
    minimumHeight: 100,
    ...(position ? { position } : {}),
  });
}

function styleTabs(group, tabs, side) {
  tabStyles[group.id] = { tabs, side };
  group.element.classList.add(`tabs-${tabs}`);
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

// Group styles are ours, Dockview does not store them with the grid.
function restore(saved) {
  background.value = panels[saved.background] ? saved.background : null;
  api.value.fromJSON(saved.dockview);
  tabStyles = { ...saved.tabs };
  for (const group of api.value.groups) {
    const style = tabStyles[group.id];
    if (style) styleTabs(group, style.tabs, style.side);
  }
  const hole = api.value.panels.find((panel) => panel.id === HoleId);
  if (hole) dressHole(hole.group);
  const numbers = api.value.panels.map((panel) => Number(panel.id.split("-").at(-1))).filter(Number.isFinite);
  nextId = Math.max(0, ...numbers) + 1;
}

function arrange() {
  arranging = true;
  const { layout, composition } = state.value;
  try {
    if (layout?.version === LayoutVersion) restore(layout);
    else compose(composition);
  } catch (failure) {
    console.warn("saved layout was not restored", failure);
    api.value.clear();
    tabStyles = {};
    compose(composition);
  }
  finishArranging();
}

// Dockview reports layout changes a little later, and arranging is not the user's edit.
function finishArranging() {
  setTimeout(() => (arranging = false), SaveDelayMs);
}

function saveLayout() {
  const groups = new Set(api.value.groups.map((group) => group.id));
  const tabs = Object.fromEntries(Object.entries(tabStyles).filter(([id]) => groups.has(id)));
  client.request("saveLayout", { layout: { version: LayoutVersion, background: background.value ?? "", dockview: api.value.toJSON(), tabs } }).catch((failure) => console.warn("layout was not saved", failure.message));
}

function scheduleSave() {
  if (arranging) return;
  clearTimeout(saveTimer);
  saveTimer = setTimeout(saveLayout, SaveDelayMs);
}

function resetLayout() {
  clearTimeout(saveTimer);
  arranging = true;
  client.request("clearLayout").catch(() => {});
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
    arrange();
    ready.onDidLayoutChange(scheduleSave);
    ready.onDidAddPopoutGroup(({ window: opened }) => watchDrags(opened.document));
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
// Wayland may not report the pointer leaving, so the last position near the border counts too.
const EdgeMargin = 24;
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
onMounted(() => watchDrags(document));
onUnmounted(() => unwatchDrags(document));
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
        <template #panel-tree><TreePanel /></template>
        <template #panel-inspector><InspectorPanel /></template>
        <template #panel-scene><ScenePanel /></template>
        <template #panel-hole><div /></template>
        <template #watermark><span /></template>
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
