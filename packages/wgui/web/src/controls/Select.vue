<script setup>
import { ChevronDown } from "lucide-vue-next";
import { computed, ref } from "vue";
import { activeContextMenu, closeContextMenu, openContextMenu } from "./contextMenu.js";

const props = defineProps({
  modelValue: { type: [String, Number], default: "" },
  options: { type: Array, default: () => [] },
  placeholder: { type: String, default: "" },
  disabled: Boolean,
  title: String,
  ariaLabel: String,
});
const emit = defineEmits(["update:modelValue", "change"]);

const trigger = ref(null);

const normalizedOptions = computed(() =>
  (props.options ?? []).map((opt) =>
    opt && typeof opt === "object"
      ? { value: opt.value, label: String(opt.label ?? opt.value ?? ""), disabled: Boolean(opt.disabled) }
      : { value: opt, label: String(opt), disabled: false },
  ),
);

const selectedIndex = computed(() =>
  normalizedOptions.value.findIndex((item) => item.value === props.modelValue),
);

const selectedOption = computed(() =>
  selectedIndex.value >= 0 ? normalizedOptions.value[selectedIndex.value] : null,
);

const displayLabel = computed(() => selectedOption.value?.label ?? props.placeholder);
const isOpen = computed(() => Boolean(trigger.value && activeContextMenu.value?.anchor === trigger.value));

function toggle() {
  if (props.disabled || !trigger.value) return;
  if (isOpen.value) {
    closeContextMenu("toggle");
    return;
  }
  const rect = trigger.value.getBoundingClientRect();
  const items = normalizedOptions.value.map((item) => ({
    id: String(item.value),
    label: item.label,
    disabled: item.disabled,
    checked: item.value === props.modelValue,
    action: () => {
      emit("update:modelValue", item.value);
      emit("change", item.value);
    },
  }));
  openContextMenu(
    { x: rect.left, y: rect.bottom + 2, target: trigger.value },
    items,
    {
      label: props.ariaLabel || props.title || "",
      minWidth: Math.round(rect.width),
      initialIndex: selectedIndex.value,
      anchor: trigger.value,
      onDismiss: (reason) => {
        if (reason === "escape" || reason === "select") trigger.value?.focus({ preventScroll: true });
      },
    },
  );
}
</script>

<template>
  <button
    ref="trigger"
    type="button"
    class="wgui-select"
    :class="{ placeholder: !selectedOption }"
    :disabled="disabled"
    :title="title"
    :aria-label="ariaLabel || title"
    aria-haspopup="listbox"
    :aria-expanded="isOpen"
    @click="toggle"
    @keydown.enter.prevent.stop="toggle"
    @keydown.space.prevent.stop="toggle"
  >
    <span class="wgui-select-label">{{ displayLabel }}</span>
    <ChevronDown :size="13" class="wgui-select-chevron" aria-hidden="true" />
  </button>
</template>
