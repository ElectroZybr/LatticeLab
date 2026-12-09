<script setup>
import { computed, inject, ref } from "vue";
import { X } from "lucide-vue-next";
import { useContextTarget } from "./controls/contextMenu.js";
import { hasIcon } from "./icons.js";
import Icon from "./Icon.vue";
import { panels, panelStatuses, panelTitles } from "./registry.js";
import { panelTitle, useLocale } from "./locale.js";

const props = defineProps({ api: { type: Object, required: true }, icon: { type: [String, Object, Function], default: null } });
const emit = defineEmits(["toggle"]);
const { t } = useLocale("wgui", "shell");
const tabEl = ref(null);
const resolveTabContext = inject("resolveTabContext", null);
useContextTarget(tabEl, "tab", () => resolveTabContext?.(props.api) ?? null);
const title = computed(() => panelTitles[props.api.id] || panelTitle(panels[props.api.component]) || props.api.title);
const status = computed(() => panelStatuses[props.api.id] || null);
const active = computed(() => props.api.group.activePanel?.id === props.api.id);
const tabIcon = computed(() => {
  const key = `panel/${props.api.component}`;
  return hasIcon(key) ? key : props.icon;
});
let selected = false;

// Dockview selects the tab on pointerdown, so by the click it is always the selected one.
function remember() {
  selected = props.api.group.activePanel?.id === props.api.id;
}
</script>

<template>
  <div
    ref="tabEl"
    class="panel-tab"
    role="tab"
    tabindex="-1"
    :aria-selected="active"
    :data-panel-id="api.id"
    :data-wgui-panel="api.component"
    :title="title"
    @pointerdown.capture="remember"
    @click="emit('toggle', selected)"
  >
    <Icon v-if="tabIcon" :name="tabIcon" class="panel-tab-icon" :size="14" />
    <span class="panel-tab-title"><bdi>{{ title }}</bdi></span>
    <span v-if="status === 'exited'" class="panel-tab-status exited" aria-hidden="true" />
    <button class="panel-tab-close" tabindex="-1" :aria-label="t('panel.close')" @pointerdown.stop @click.stop="api.close()"><X :size="12" /></button>
  </div>
</template>
