<script setup>
import { computed, ref, watch } from "vue";
import TitleBarItems from "./TitleBarItems.vue";

const props = defineProps({
  items: { type: Array, default: () => [] },
  context: { type: Object, required: true },
});

const barEl = ref(null);
const openCategory = ref(null);

const categories = computed(() => props.items.filter((item) => item.kind === "category"));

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

watch(() => openCategory.value !== null, (open, _, cleanup) => {
  if (!open) return;
  const root = barEl.value;
  if (!root) return;
  const doc = root.ownerDocument;
  const outside = (event) => { if (!root.contains(event.target)) openCategory.value = null; };
  doc.addEventListener("pointerdown", outside, true);
  cleanup(() => doc.removeEventListener("pointerdown", outside, true));
});
</script>

<template>
  <div v-if="items.length" ref="barEl" class="panel-header-bar"
    @pointerdown.stop @focusout="leaveMenus" @keydown.esc.stop.prevent="openCategory = null">
    <TitleBarItems :items="items" :context="context" :open-category="openCategory"
      :action-size="14" action-class="header-action panel-header-action" menu-class="panel-header-menu"
      @update:open-category="setCategory" />
  </div>
</template>
