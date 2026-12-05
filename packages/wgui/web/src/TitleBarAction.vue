<script setup>
import { computed, ref, watch } from "vue";
import { client } from "./client.js";
import { translate } from "./locale.js";
import { actionAvailable, titleBarActionIcons } from "./titleBarActions.js";

const props = defineProps({ action: { type: Object, required: true }, ready: Boolean });
const icon = computed(() => titleBarActionIcons.get(props.action.icon));
const label = computed(() => {
  const { label, locale, fallback } = props.action;
  if (!locale) return label;
  const translated = translate(locale.toLowerCase(), label);
  return translated === label ? fallback : translated;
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
    await client.request("invoke", { id: props.action.export });
  } catch (failure) {
    error.value = failure.message;
  } finally {
    pending.value = false;
  }
}
</script>

<template>
  <button type="button" class="titlebar-action wgui-ghost-btn" :data-wgui-titlebar-item="action.id"
    :disabled="disabled" :aria-label="label" :title="error || label" @click="invoke">
    <component :is="icon" v-if="icon" :size="15" aria-hidden="true" />
    <span v-else>{{ label }}</span>
  </button>
</template>
