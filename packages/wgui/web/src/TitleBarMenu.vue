<script setup>
import { nextTick, onBeforeUnmount, provide, ref, shallowReactive, useId, watch } from "vue";
import { client } from "./client.js";
import { hasIcon } from "./icons.js";
import Icon from "./Icon.vue";
import { translate } from "./locale.js";
import TitleBarEntry from "./TitleBarEntry.vue";
import TitleBarPopup from "./TitleBarPopup.vue";

const props = defineProps({ category: Object, context: Object, expanded: Boolean });
const emit = defineEmits(["update:expanded"]);
const trigger = ref(null);
const list = ref(null);
const id = useId();
const values = shallowReactive(new Map());
const subscriptions = new Map();
provide("titleBarValues", values);

function entryTitle(entry) {
  if (!entry.locale) return entry.label;
  const translated = translate(entry.locale.toLowerCase(), entry.label);
  return translated === entry.label && entry.fallback ? entry.fallback : translated;
}

function parameterIds(items, ids = new Set()) {
  for (const item of items) {
    if (item.kind === "group") parameterIds(item.items, ids);
    else if (item.kind === "choice" || item.kind === "toggle") ids.add(item.export);
    else if (item.kind === "action" && item.enabledBy != null) ids.add(item.enabledBy);
  }
  return ids;
}

// A category keeps its values ready while its popup is closed. The client shares these watches with inspectors.
watch(() => props.category.items, (items) => {
  const ids = parameterIds(items);
  for (const [id, stop] of subscriptions) {
    if (ids.has(id)) continue;
    stop();
    subscriptions.delete(id);
    values.delete(id);
  }
  for (const id of ids) {
    if (subscriptions.has(id)) continue;
    subscriptions.set(id, client.watch(id, (value, link) => values.set(id, { value, link })));
  }
}, { immediate: true });

onBeforeUnmount(() => {
  for (const stop of subscriptions.values()) stop();
});

function close() {
  if (!props.expanded) return;
  trigger.value?.focus();
  emit("update:expanded", false);
}

function openOnHover(event) {
  if (event.pointerType === "mouse" && event.buttons === 0 && props.context.ready && !props.expanded)
    emit("update:expanded", true);
}

async function navigate(event, direction) {
  if (!props.context.ready) return;
  event.preventDefault();
  emit("update:expanded", true);
  await nextTick();
  list.value?.focusEdge(direction);
}
</script>

<template>
  <div class="titlebar-menu">
    <button ref="trigger" type="button" class="titlebar-menu-trigger" :aria-expanded="expanded" :aria-controls="id"
      :disabled="!context.ready" @click="emit('update:expanded', !expanded)"
      @pointerenter="openOnHover"
      @keydown.down="navigate($event, 1)" @keydown.up="navigate($event, -1)">
      <Icon v-if="category.icon && hasIcon(category.icon)" :name="category.icon" :size="14" />
      {{ entryTitle(category) }}
    </button>
    <TitleBarPopup v-if="expanded" :id="id" ref="list" :anchor="trigger" @back="close" @dismiss="emit('update:expanded', false)">
      <TitleBarEntry v-for="item in category.items" :key="item.id" :entry="item" :context="context"
        section @done="close" />
    </TitleBarPopup>
  </div>
</template>
