<script setup>
import { computed, ref } from "vue";
import { formatValue, parseInput } from "./format.js";

// `text` is an alternate display of the value until edited; `parse` can recognize application-specific input.
const props = defineProps({ value: null, type: String, width: Number, text: String, parse: Function });
const emit = defineEmits(["commit", "invalid"]);

// Shows the live value until edited; commits on Enter or on leaving the field.
const draft = ref(null);
const shown = computed(() => draft.value ?? props.text ?? formatValue(props.value, props.type));

function finish() {
  if (draft.value === null) return;
  const text = draft.value;
  draft.value = null;
  try {
    emit("commit", (props.parse ?? parseInput)(text, props.type));
  } catch (failure) {
    emit("invalid", failure);
  }
}
</script>

<template>
  <input
    type="text"
    :style="width ? { width: `${width}px` } : undefined"
    :value="shown"
    @input="draft = $event.target.value"
    @blur="finish"
    @keydown.enter="$event.target.blur()"
    @keydown.esc="draft = null"
  />
</template>
