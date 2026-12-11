<script setup>
import { computed, inject, ref } from "vue";
import { X } from "lucide-vue-next";
import { useContextTarget } from "./controls/contextMenu.js";
import { hasIcon } from "./icons.js";
import Icon from "./Icon.vue";
import { panels, panelStatuses, panelTitles } from "./registry.js";
import { panelTitle, useLocale } from "./locale.js";

const props = defineProps({
  panelId: { type: String, required: true },
  kind: { type: String, required: true },
  groupId: { type: String, required: true },
  active: Boolean,
  icon: { type: [String, Object, Function], default: null },
});
const emit = defineEmits(["select", "toggle", "close"]);
const { t } = useLocale("wgui", "shell");
const tabEl = ref(null);
const resolveTabContext = inject("resolveTabContext", null);
useContextTarget(tabEl, "tab", () => resolveTabContext?.(props.panelId, props.groupId) ?? null);
const title = computed(() => panelTitles[props.panelId] || panelTitle(panels[props.kind]) || props.kind);
const status = computed(() => panelStatuses[props.panelId] || null);
const tabIcon = computed(() => {
  const key = `panel/${props.kind}`;
  return hasIcon(key) ? key : props.icon;
});
let selected = false;

function onPointerDown() {
  selected = props.active;
  emit("select");
}
</script>

<template>
  <div
    ref="tabEl"
    class="panel-tab"
    role="tab"
    tabindex="-1"
    :aria-selected="active"
    :data-panel-id="panelId"
    :data-wgui-panel="kind"
    :title="title"
    @pointerdown.capture="onPointerDown"
    @click="emit('toggle', selected)"
  >
    <Icon v-if="tabIcon" :name="tabIcon" class="panel-tab-icon" :size="14" />
    <span class="panel-tab-title"><bdi>{{ title }}</bdi></span>
    <span v-if="status === 'exited'" class="panel-tab-status exited" aria-hidden="true" />
    <button class="panel-tab-close" tabindex="-1" :aria-label="t('panel.close')" @pointerdown.stop @click.stop="emit('close')">
      <X :size="12" />
    </button>
  </div>
</template>
