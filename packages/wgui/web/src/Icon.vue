<script setup>
import { computed } from "vue";
import { resolveIcon } from "./icons.js";

const props = defineProps({
  name: { type: [String, Object, Function], default: null },
  fallback: { type: [String, Object, Function], default: null },
  size: { type: Number, default: 15 },
  label: { type: String, default: "" },
});

const resolved = computed(() => resolveIcon(props.name) ?? (props.fallback ? resolveIcon(props.fallback) : null));
</script>

<template>
  <component
    :is="resolved.component"
    v-if="resolved?.kind === 'component'"
    class="wgui-icon"
    :size="size"
    :aria-hidden="!label || undefined"
    :aria-label="label || undefined"
  />
  <span
    v-else-if="resolved?.kind === 'mask'"
    class="wgui-icon wgui-icon-mask"
    :style="{ width: `${size}px`, height: `${size}px`, '--wgui-icon-url': `url(${JSON.stringify(resolved.url)})` }"
    :role="label ? 'img' : undefined"
    :aria-hidden="!label || undefined"
    :aria-label="label || undefined"
  />
  <img
    v-else-if="resolved?.kind === 'image'"
    class="wgui-icon wgui-icon-image"
    :src="resolved.url"
    :width="size"
    :height="size"
    :alt="label"
    :aria-hidden="!label || undefined"
    draggable="false"
  />
  <slot v-else />
</template>
