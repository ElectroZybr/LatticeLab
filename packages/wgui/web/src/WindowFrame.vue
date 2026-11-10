<script setup>
import { Undo2 } from "lucide-vue-next";
import { panels, underlay } from "./registry.js";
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
defineEmits(["open", "reset", "return"]);
</script>

<template>
  <header class="titlebar">
    <div v-if="main" class="brand">Lattice<span>Lab</span></div>
    <nav v-if="main" class="menu">
      <button v-for="(panel, kind) in panels" :key="kind" :disabled="!ready" @click="$emit('open', kind)">{{ panel.title }}</button>
    </nav>
    <select v-else class="menu-select compact" aria-label="Открыть панель" value="" @change="$emit('open', $event.target.value); $event.target.value = ''">
      <option value="">+ Панель</option>
      <option v-for="(panel, kind) in panels" :key="kind" :value="kind">{{ panel.title }}</option>
    </select>
    <nav class="menu">
      <button v-if="main" :disabled="!ready" title="Вернуть раскладку из composition.toml" @click="$emit('reset')">Сбросить</button>
      <button v-else title="Вернуть панели в главное окно" aria-label="Вернуть панели в главное окно" @click="$emit('return')"><Undo2 :size="14" /></button>
    </nav>
    <div class="drag-space" />
    <span v-if="connection" class="connection" :class="connection.online ? 'online' : 'offline'">{{ connection.text }}</span>
    <WindowControls :target="target" />
  </header>
  <div v-if="showUnderlay && underlay" class="background-layer"><FrameView :area="name" :source="underlay.frames" /></div>
</template>
