<script setup>
import { computed, ref, watch } from "vue";
import { underlay } from "./registry.js";
import { useClient } from "./panel/mirror.ts";
import FrameView from "./FrameView.vue";
import TitleBarItems from "./TitleBarItems.vue";
import WindowControls from "./WindowControls.vue";
import { isContextMenuOpen, isEditableElement } from "./controls/contextMenu.js";
import { stepWindowHeader, windowHeaderTarget } from "./panelFocus.js";

// What every window has around its grid: the title bar and, while there is an empty place to see it through, the layer
// under the grid: the frames of the underlay panel's source for this window.
const props = defineProps({
  target: { type: Object, required: true },
  name: { type: String, required: true },
  showUnderlay: Boolean,
  titleBar: Object,
  controlsInTabs: Boolean,
  fallbackControls: Boolean,
  ready: Boolean,
  connection: { type: Object, default: null },
});
const state = useClient();
const zones = computed(() => props.titleBar?.zones ?? { left: [], center: [], right: [] });
const categories = computed(() =>
  [...zones.value.left, ...zones.value.center, ...zones.value.right].filter((item) => item.kind === "category"),
);
const barEl = ref(null);
const openCategory = ref(null);
const context = computed(() => ({
  windowName: props.name,
  ready: props.ready && state.value.connected,
  connection: props.connection,
}));

function setCategory(id, open) {
  if (open) openCategory.value = id;
  else if (openCategory.value === id) openCategory.value = null;
}

function leaveMenus(event) {
  if (event.relatedTarget && !event.currentTarget.contains(event.relatedTarget)) openCategory.value = null;
}

function navigateHeader(event) {
  if (event.defaultPrevented || event.altKey || event.ctrlKey || event.metaKey || event.shiftKey) return;
  const direction = event.key === "ArrowLeft" ? "left" : event.key === "ArrowRight" ? "right" : null;
  if (!direction) return;
  const editable = isEditableElement(event.target);
  if ((editable && !editable.readOnly) || event.target.matches('select, input[type="range"], input[type="radio"]')) return;
  if (isContextMenuOpen(barEl.value.ownerDocument.defaultView)) return;
  if (stepWindowHeader(windowHeaderTarget(barEl.value), direction)) {
    event.preventDefault();
    event.stopPropagation();
  }
}

watch(categories, (available) => {
  if (!available.some(({ id }) => id === openCategory.value)) openCategory.value = null;
});

// Moving focus between category buttons during a click stays inside the same title bar.
watch(() => openCategory.value !== null, (open, _, cleanup) => {
  if (!open) return;
  const bar = barEl.value;
  if (!bar) return;
  const document = bar.ownerDocument;
  const outside = (event) => { if (!bar.contains(event.target)) openCategory.value = null; };
  document.addEventListener("pointerdown", outside, true);
  cleanup(() => document.removeEventListener("pointerdown", outside, true));
});
</script>

<template>
  <header v-if="titleBar || (target.wguiWindow && !controlsInTabs)" ref="barEl" class="titlebar"
    @focusout="leaveMenus" @keydown="navigateHeader" @keydown.esc.stop.prevent="openCategory = null">
    <div v-if="zones.left.length" class="titlebar-items titlebar-left">
      <TitleBarItems :items="zones.left" :context="context" :open-category="openCategory"
        @update:open-category="setCategory" />
    </div>
    <div v-if="zones.center.length" class="titlebar-items titlebar-center">
      <TitleBarItems :items="zones.center" :context="context" :open-category="openCategory"
        @update:open-category="setCategory" />
    </div>
    <div v-if="zones.right.length" class="titlebar-items titlebar-right">
      <TitleBarItems :items="zones.right" :context="context" :open-category="openCategory"
        @update:open-category="setCategory" />
    </div>
    <WindowControls v-else-if="fallbackControls && !controlsInTabs" :target="target" />
  </header>
  <div v-if="showUnderlay && underlay" class="background-layer"><FrameView :area="name" :source="underlay.frames" /></div>
</template>
