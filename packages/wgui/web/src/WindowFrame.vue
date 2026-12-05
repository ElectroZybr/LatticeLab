<script setup>
import { computed, ref, watch } from "vue";
import { underlay } from "./registry.js";
import { useClient } from "./useClient.js";
import FrameView from "./FrameView.vue";
import TitleBarAction from "./TitleBarAction.vue";
import TitleBarMenu from "./TitleBarMenu.vue";
import WindowControls from "./WindowControls.vue";

// What every window has around its grid: the title bar and, while there is an empty place to see it through, the layer
// under the grid: the frames of the underlay panel's source for this window.
const props = defineProps({
  target: { type: Object, required: true },
  name: { type: String, required: true },
  showUnderlay: Boolean,
  titleBar: Object,
  controlsInTabs: Boolean,
  ready: Boolean,
  connection: { type: Object, default: null },
});
const state = useClient();
const categories = computed(() => props.titleBar?.categories ?? []);
const menuBar = ref(null);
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

watch(categories, (available) => {
  if (!available.some(({ id }) => id === openCategory.value)) openCategory.value = null;
});

// Moving focus between category buttons during a click stays inside the same menu bar.
watch(() => openCategory.value !== null, (open, _, cleanup) => {
  if (!open) return;
  const bar = menuBar.value;
  const document = bar.ownerDocument;
  const outside = (event) => { if (!bar.contains(event.target)) openCategory.value = null; };
  document.addEventListener("pointerdown", outside, true);
  cleanup(() => document.removeEventListener("pointerdown", outside, true));
});
</script>

<template>
  <header v-if="titleBar || (target.wguiWindow && !controlsInTabs)" class="titlebar">
    <div v-if="categories.length" ref="menuBar" class="titlebar-items titlebar-left"
      @focusout="leaveMenus" @keydown.esc.stop.prevent="openCategory = null">
      <div v-for="category in categories" :key="category.id" :data-wgui-titlebar-item="category.id">
        <TitleBarMenu :category="category" :context="context" :expanded="openCategory === category.id"
          @update:expanded="setCategory(category.id, $event)" />
      </div>
    </div>
    <div v-if="titleBar && (titleBar.actions.length || titleBar.widgets.length)" class="titlebar-items titlebar-center">
      <TitleBarAction v-for="action in titleBar.actions" :key="action.id" :action="action" :ready="context.ready" />
      <div v-for="item in titleBar.widgets" :key="item.id" :data-wgui-package="item.packageName" :data-wgui-titlebar-item="item.id">
        <component :is="item.view" :context="{ ...context, widgetId: item.id }" />
      </div>
    </div>
    <WindowControls :target="target" />
  </header>
  <div v-if="showUnderlay && underlay" class="background-layer"><FrameView :area="name" :source="underlay.frames" /></div>
</template>
