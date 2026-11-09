<script setup>
import { X } from "lucide-vue-next";

const props = defineProps({ api: { type: Object, required: true }, icon: { type: [Object, Function], default: null } });
const emit = defineEmits(["toggle"]);
let selected = false;

// Dockview selects the tab on pointerdown, so by the click it is always the selected one.
function remember() {
  selected = props.api.group.activePanel?.id === props.api.id;
}
</script>

<template>
  <div class="panel-tab" :title="api.title" @pointerdown.capture="remember" @click="emit('toggle', selected)">
    <component :is="icon" v-if="icon" class="panel-tab-icon" :size="14" />
    <span class="panel-tab-title">{{ api.title }}</span>
    <button class="panel-tab-close" aria-label="Закрыть" @pointerdown.stop @click.stop="api.close()"><X :size="12" /></button>
  </div>
</template>
