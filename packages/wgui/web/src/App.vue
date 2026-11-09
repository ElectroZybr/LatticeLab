<script setup>
import { computed, onMounted, onUnmounted, ref, watch } from "vue";
import { DockviewVue, getPanelData, themeAbyss } from "dockview-vue";
import TreePanel from "./panels/TreePanel.vue";
import InspectorPanel from "./panels/InspectorPanel.vue";
import ScenePanel from "./panels/ScenePanel.vue";
import WindowControls from "./WindowControls.vue";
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

function styleTabs(group, tabs, edge) {
  group.element.classList.add(`tabs-${tabs}`);
  group.api.setHeaderPosition(tabs === "rail" ? (edge === "right" ? "right" : "left") : "top");
  if (tabs === "none") group.header.hidden = true;
}

function composeGroup(description, center) {
  const { edge, size = 320, tabs = "standard", panels: names = [] } = description;
  let position;
  if (edge) {
    const id = `edge-${edge}`;
    api.value.addEdgeGroup(edge, { id, initialSize: size, minimumSize: 120, autoReveal: true });
    position = { referenceGroup: id };
  } else if (center.last) {
    position = { referenceGroup: center.last, direction: "right" };
  }
  let first = null;
  for (const name of names) {
    if (!panels[name]) continue;
    const panel = open(name, first ? { referenceGroup: first.group } : position);
    first = first ?? panel;
  }
  if (!first) return;
  if (!edge) center.last = first.group;
  styleTabs(first.group, tabs, edge);
}

function compose(composition) {
  background.value = panels[composition.background] ? composition.background : null;
  const center = {};
  for (const group of composition.group ?? []) composeGroup(group, center);
}

watch(
  [api, () => state.value.composition],
  ([ready, composition]) => {
    if (!ready || !composition || composed) return;
    composed = true;
    compose(composition);
  },
  { immediate: true },
);

const popoutUrl = new URL("popout.html", location.href).href;

// Dockview refuses to pop out an edge group: its panels leave through a floating group first.
function detachFromEdge(item) {
  const panels = item.panels ?? [item];
  if (panels[0].group.api.location.type !== "edge") return item;
  api.value.addFloatingGroup(panels[0]);
  const floating = panels[0].group;
  for (const panel of panels.slice(1)) panel.api.moveTo({ group: floating });
  return floating;
}

// The window takes the size of the panel, measured before an edge group is detached.
function popOut(item) {
  const bounds = (item.element ?? item.group.element).getBoundingClientRect();
  const position = {
    left: window.screenX + bounds.left,
    top: window.screenY + bounds.top,
    width: Math.max(bounds.width, MinimumWindowWidth),
    height: Math.max(bounds.height, MinimumWindowHeight),
  };
  api.value.addPopoutGroup(detachFromEdge(item), { popoutUrl, position });
}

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

function trackPosition(event) {
  const { clientX: x, clientY: y } = event;
  nearEdge = x < EdgeMargin || y < EdgeMargin || x > innerWidth - EdgeMargin || y > innerHeight - EdgeMargin;
  outside = false;
}

function endDrag(event) {
  dragging.value = false;
  const beyond = event.clientX < 0 || event.clientY < 0 || event.clientX > innerWidth || event.clientY > innerHeight;
  const released = !dropped && (outside || nearEdge || beyond);
  const panel = released && draggedPanel ? api.value.panels.find((candidate) => candidate.id === draggedPanel) : null;
  draggedPanel = null;
  if (panel) popOut(panel);
}

const leaveWindow = (event) => {
  if (!event.relatedTarget) outside = true;
};
const markDropped = () => (dropped = true);

const listeners = { dragstart: startDrag, dragover: trackPosition, dragleave: leaveWindow, drop: markDropped, dragend: endDrag };
onMounted(() => Object.entries(listeners).forEach(([name, listener]) => document.addEventListener(name, listener, true)));
onUnmounted(() => Object.entries(listeners).forEach(([name, listener]) => document.removeEventListener(name, listener, true)));
</script>

<template>
  <main class="workspace" :class="{ layered: background, dragging }">
    <header class="titlebar">
      <div class="brand">Lattice<span>Lab</span></div>
      <nav class="menu">
        <button v-for="(panel, name) in panels" :key="name" :disabled="!api" @click="open(name)">{{ panel.title }}</button>
      </nav>
      <div class="drag-space" />
      <span class="connection" :class="connection.online ? 'online' : 'offline'">{{ connection.text }}</span>
      <WindowControls :target="mainWindow" />
    </header>
    <section class="stage">
      <div v-if="background" class="background-layer"><component :is="panels[background].view" /></div>
      <DockviewVue class="dock" :theme="theme" dnd-strategy="html5" :popout-url="popoutUrl" :get-tab-context-menu-items="tabMenu" @ready="api = $event.api">
        <template #panel-tree><TreePanel /></template>
        <template #panel-inspector><InspectorPanel /></template>
        <template #panel-scene><ScenePanel /></template>
        <template #watermark><span /></template>
        <template #rightHeaderActions="{ group }">
          <WindowControls v-if="group.api.location.type === 'popout'" :target="group.api.location.getWindow()" />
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
