<script setup>
import { computed } from "vue";
import { X } from "lucide-vue-next";
import { panels } from "./registry.js";
import { panelTitle, useLocale } from "./locale.js";

const props = defineProps({ api: { type: Object, required: true }, icon: { type: [Object, Function], default: null } });
const emit = defineEmits(["toggle"]);
const { t } = useLocale("wgui", "shell");
const title = computed(() => panelTitle(panels[props.api.component]) || props.api.title);
let selected = false;

// Dockview selects the tab on pointerdown, so by the click it is always the selected one.
function remember() {
  selected = props.api.group.activePanel?.id === props.api.id;
}
</script>

<template>
  <div class="panel-tab" :title="title" @pointerdown.capture="remember" @click="emit('toggle', selected)">
    <component :is="icon" v-if="icon" class="panel-tab-icon" :size="14" />
    <span class="panel-tab-title">{{ title }}</span>
    <button class="panel-tab-close" :aria-label="t('panel.close', null, 'Close')" @pointerdown.stop @click.stop="api.close()"><X :size="12" /></button>
  </div>
</template>
