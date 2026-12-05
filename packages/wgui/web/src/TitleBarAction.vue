<script setup>
import { computed, ref, watch } from "vue";
import { client } from "./client.js";
import { hasIcon } from "./icons.js";
import Icon from "./Icon.vue";
import { translate } from "./locale.js";
import { actionAvailable, resolveActionArgs } from "./titleBarActions.js";

const props = defineProps({
  action: { type: Object, required: true },
  ready: Boolean,
  context: { type: Object, default: () => ({}) },
  size: { type: Number, default: 15 },
});
const hasActionIcon = computed(() => hasIcon(props.action.icon));
const label = computed(() => {
  const { label, locale, fallback } = props.action;
  if (!locale) return label;
  const translated = translate(locale.toLowerCase(), label);
  return translated === label ? (fallback ?? label) : translated;
});
const value = ref(null);
const pending = ref(false);
const error = ref("");
const disabled = computed(() => !props.ready || !actionAvailable(props.action.enabledBy, value.value));

watch([() => props.action.enabledBy, () => props.ready], ([id, ready], _, cleanup) => {
  value.value = null;
  if (ready && id != null) cleanup(client.watch(id, (next) => { value.value = next; }));
}, { immediate: true });

async function invoke() {
  if (disabled.value || pending.value) return;
  pending.value = true;
  error.value = "";
  try {
    const args = resolveActionArgs(props.action.args, props.context);
    await client.request("invoke", args.length ? { id: props.action.export, args } : { id: props.action.export });
  } catch (failure) {
    console.warn("titlebar action failed", props.action.label, failure);
    error.value = failure.message;
  } finally {
    pending.value = false;
  }
}
</script>

<template>
  <button type="button" class="titlebar-action" :class="{ 'titlebar-action-danger': action.tone === 'danger' }"
    :data-wgui-titlebar-item="action.id" :disabled="disabled" :aria-label="label" :title="error || label" @click="invoke">
    <Icon v-if="hasActionIcon" :name="action.icon" :size="size" />
    <span v-else>{{ label }}</span>
  </button>
</template>
