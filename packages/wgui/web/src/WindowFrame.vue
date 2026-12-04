<script setup>
import { computed } from "vue";
import { Undo2 } from "lucide-vue-next";
import { panels, underlay } from "./registry.js";
import { locale, panelTitle, useLocale } from "./locale.js";
import Select from "./controls/Select.vue";
import FrameView from "./FrameView.vue";
import WindowControls from "./WindowControls.vue";

// What every window has around its grid: the title bar and, while there is an empty place to see it through, the layer
// under the grid: the frames of the underlay panel's source for this window.
defineProps({
  target: { type: Object, required: true },
  name: { type: String, required: true },
  showUnderlay: Boolean,
  main: Boolean,
  ready: Boolean,
  connection: { type: Object, default: null },
});
defineEmits(["open", "return"]);

const { t } = useLocale("wgui", "shell");
const panelList = computed(() =>
  Object.entries(panels)
    .map(([kind, panel]) => ({ kind, title: panelTitle(panel) }))
    .sort((a, b) => a.title.localeCompare(b.title, locale.value)),
);
const panelOptions = computed(() => panelList.value.map((entry) => ({ value: entry.kind, label: entry.title })));
</script>

<template>
  <header class="titlebar">
    <div v-if="main" class="brand">Lattice<span>Lab</span></div>
    <nav v-if="main" class="menu">
      <button v-for="entry in panelList" :key="entry.kind" :disabled="!ready" @click="$emit('open', entry.kind)">{{ entry.title }}</button>
    </nav>
    <Select
      v-else
      class="menu-select compact"
      :options="panelOptions"
      :placeholder="t('window.add_panel')"
      :aria-label="t('window.open_panel')"
      @update:model-value="$emit('open', $event)"
    />
    <nav v-if="!main" class="menu">
      <button :title="t('window.return_panels')" :aria-label="t('window.return_panels')" @click="$emit('return')"><Undo2 :size="14" /></button>
    </nav>
    <div class="drag-space" />
    <span v-if="connection" class="connection" :class="connection.online ? 'online' : 'offline'">{{ connection.text }}</span>
    <WindowControls :target="target" />
  </header>
  <div v-if="showUnderlay && underlay" class="background-layer"><FrameView :area="name" :source="underlay.frames" /></div>
</template>
